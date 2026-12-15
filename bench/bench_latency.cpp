// Latency and throughput benchmarks for the order book.
//
// Each scenario is run twice over the identical, pre-generated op stream:
//   1. latency pass:    every operation is timed individually, so we get the
//                       full distribution (p50 / p99 / p99.9 / max) per op type.
//   2. throughput pass: the same stream replayed on a fresh book with no
//                       per-op timers, giving honest ops/sec.
// Random number generation and workload decisions happen before timing, so the
// numbers measure the book and nothing else.
//
// Usage: lob_bench [--ops N] [--seed S] [--csv path]

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

#include "lob/order_book.hpp"

using namespace lob;
using Clock = std::chrono::steady_clock;

namespace {

// Keep the compiler from optimising away results we never read.
template <typename T>
inline void do_not_optimize(const T& value) {
#if defined(__GNUC__) || defined(__clang__)
    asm volatile("" : : "g"(&value) : "memory");
#else
    (void)value;
#endif
}

enum class OpKind : std::uint8_t { Add, Aggress, Cancel, Modify };
const char* kind_name(OpKind k) {
    switch (k) {
        case OpKind::Add:     return "add (passive)";
        case OpKind::Aggress: return "add (crossing)";
        case OpKind::Cancel:  return "cancel";
        case OpKind::Modify:  return "modify";
    }
    return "?";
}

struct Op {
    OpKind       kind;
    OrderRequest req;    // Add / Aggress
    OrderId      target; // Cancel / Modify
    Price        price;  // Modify
    Quantity     qty;    // Modify
};

// Run an op against the book. Returns number of trades produced.
inline std::size_t apply(OrderBook& book, const Op& op, std::vector<Trade>& trades) {
    trades.clear();
    switch (op.kind) {
        case OpKind::Add:
        case OpKind::Aggress: book.submit(op.req, trades); break;
        case OpKind::Cancel:  book.cancel(op.target); break;
        case OpKind::Modify:  book.modify(op.target, op.price, op.qty, trades); break;
    }
    return trades.size();
}

// Live-order tracker used only while *generating* the workload, so cancels
// and modifies target orders that really are on the book.
class LiveSet {
public:
    void add(OrderId id) {
        pos_[id] = ids_.size();
        ids_.push_back(id);
    }
    void remove(OrderId id) {
        auto it = pos_.find(id);
        if (it == pos_.end()) return;
        const std::size_t i = it->second;
        ids_[i]             = ids_.back();
        pos_[ids_[i]]       = i;
        ids_.pop_back();
        pos_.erase(it);
    }
    template <typename Rng>
    OrderId random(Rng& rng) const { return ids_[rng() % ids_.size()]; }
    bool        empty() const { return ids_.empty(); }
    std::size_t size() const { return ids_.size(); }

private:
    std::vector<OrderId>                     ids_;
    std::unordered_map<OrderId, std::size_t> pos_;
};

struct Scenario {
    std::string     name;
    std::string     description;
    std::vector<Op> warmup;  // builds the starting book; not measured
    std::vector<Op> ops;     // measured
};

// Simulate the stream against a scratch book so every generated cancel or
// modify refers to an order that is actually resting at that moment.
void track(OrderBook& book, LiveSet& live, const Op& op, std::vector<Trade>& trades) {
    apply(book, op, trades);
    for (const auto& t : trades) {
        if (!book.find(t.maker_id)) live.remove(t.maker_id);
    }
    switch (op.kind) {
        case OpKind::Add:
        case OpKind::Aggress:
            if (book.find(op.req.id)) live.add(op.req.id);
            break;
        case OpKind::Cancel: live.remove(op.target); break;
        case OpKind::Modify:
            if (!book.find(op.target)) live.remove(op.target);
            break;
    }
}

// ── Scenario generators ──────────────────────────────────────────────────────

constexpr Price kMid = 100'000;

Scenario make_passive_inserts(std::size_t n, std::uint64_t seed) {
    Scenario s{"insert", "passive limit orders into a book spread over ~2,000 levels", {}, {}};
    std::mt19937_64                         rng(seed);
    std::uniform_int_distribution<Price>    offset(1, 1000);
    std::uniform_int_distribution<Quantity> qty(1, 100);
    for (std::size_t i = 0; i < n; ++i) {
        const bool  buy   = rng() & 1;
        const Price price = buy ? kMid - offset(rng) : kMid + offset(rng);
        s.ops.push_back({OpKind::Add,
                         {i + 1, buy ? Side::Buy : Side::Sell, OrderType::Limit, TimeInForce::GTC, price, qty(rng)},
                         0, 0, 0});
    }
    return s;
}

Scenario make_cancels(std::size_t n, std::uint64_t seed) {
    Scenario s{"cancel", "cancel every order of a deep book, in random order", {}, {}};
    std::mt19937_64                         rng(seed);
    std::uniform_int_distribution<Price>    offset(1, 1000);
    std::uniform_int_distribution<Quantity> qty(1, 100);
    std::vector<OrderId>                    ids;
    for (std::size_t i = 0; i < n; ++i) {
        const bool  buy   = rng() & 1;
        const Price price = buy ? kMid - offset(rng) : kMid + offset(rng);
        s.warmup.push_back({OpKind::Add,
                            {i + 1, buy ? Side::Buy : Side::Sell, OrderType::Limit, TimeInForce::GTC, price, qty(rng)},
                            0, 0, 0});
        ids.push_back(i + 1);
    }
    std::shuffle(ids.begin(), ids.end(), rng);
    for (OrderId id : ids) s.ops.push_back({OpKind::Cancel, {}, id, 0, 0});
    return s;
}

// A rough imitation of real order flow: the mid price random-walks, most
// messages are passive quotes near the touch, a large share are cancels (on
// real venues cancels outnumber trades by an order of magnitude), and a
// minority are aggressive orders that take liquidity.
Scenario make_mixed(std::size_t n, std::uint64_t seed) {
    Scenario s{"mixed", "realistic flow: 50% quote, 35% cancel, 10% take, 5% modify", {}, {}};
    std::mt19937_64                         rng(seed);
    std::uniform_int_distribution<int>      pct(0, 99);
    std::uniform_int_distribution<Price>    near(0, 20);
    std::uniform_int_distribution<Quantity> qty(1, 100);
    std::uniform_int_distribution<Quantity> take_qty(1, 300);

    OrderBook          scratch(1 << 20);
    LiveSet            live;
    std::vector<Trade> trades;
    OrderId            next_id = 1;
    Price              mid     = kMid;

    auto quote = [&] {
        const bool  buy   = rng() & 1;
        const Price price = buy ? mid - 1 - near(rng) : mid + 1 + near(rng);
        return Op{OpKind::Add,
                  {next_id++, buy ? Side::Buy : Side::Sell, OrderType::Limit, TimeInForce::GTC, price, qty(rng)},
                  0, 0, 0};
    };

    // Warm-up: build a book of ~10k resting orders around the mid.
    for (int i = 0; i < 10'000; ++i) {
        Op op = quote();
        track(scratch, live, op, trades);
        s.warmup.push_back(op);
    }

    for (std::size_t i = 0; i < n; ++i) {
        if (pct(rng) < 5) mid += (rng() & 1) ? 1 : -1;  // drift

        const int roll = pct(rng);
        Op        op;
        if (roll < 50 || live.size() < 1000) {
            op = quote();
        } else if (roll < 85) {
            op = {OpKind::Cancel, {}, live.random(rng), 0, 0};
        } else if (roll < 95) {
            const bool buy  = rng() & 1;
            const bool mkt  = pct(rng) < 30;
            op = {OpKind::Aggress,
                  {next_id++, buy ? Side::Buy : Side::Sell, mkt ? OrderType::Market : OrderType::Limit,
                   TimeInForce::IOC, buy ? mid + 5 : mid - 5, take_qty(rng)},
                  0, 0, 0};
        } else {
            const OrderId id = live.random(rng);
            const Order*  o  = scratch.find(id);
            const bool    down = pct(rng) < 60;  // mostly size-downs that keep priority
            op = {OpKind::Modify, {}, id, down ? o->price : o->price + ((rng() & 1) ? 1 : -1),
                  down ? std::max<Quantity>(1, o->remaining / 2) : qty(rng)};
        }
        track(scratch, live, op, trades);
        s.ops.push_back(op);
    }
    return s;
}

// ── Measurement ──────────────────────────────────────────────────────────────

struct Stats {
    std::size_t count = 0;
    double      mean = 0, p50 = 0, p90 = 0, p99 = 0, p999 = 0, max = 0;
};

Stats summarise(std::vector<std::uint32_t>& ns) {
    Stats st;
    if (ns.empty()) return st;
    std::sort(ns.begin(), ns.end());
    auto pct = [&](double p) {
        const auto idx = static_cast<std::size_t>(p * static_cast<double>(ns.size() - 1));
        return static_cast<double>(ns[idx]);
    };
    double sum = 0;
    for (auto v : ns) sum += v;
    st.count = ns.size();
    st.mean  = sum / static_cast<double>(ns.size());
    st.p50   = pct(0.50);
    st.p90   = pct(0.90);
    st.p99   = pct(0.99);
    st.p999  = pct(0.999);
    st.max   = static_cast<double>(ns.back());
    return st;
}

double timer_overhead_ns() {
    std::vector<std::uint32_t> samples(200'000);
    for (auto& s : samples) {
        const auto t0 = Clock::now();
        const auto t1 = Clock::now();
        s = static_cast<std::uint32_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
    }
    std::sort(samples.begin(), samples.end());
    return samples[samples.size() / 2];
}

struct Result {
    std::string                  scenario;
    std::map<OpKind, Stats>      by_kind;
    Stats                        all;
    double                       ops_per_sec = 0;
    std::size_t                  trades      = 0;
};

Result run(const Scenario& sc) {
    Result             res{sc.name, {}, {}, 0, 0};
    std::vector<Trade> trades;
    trades.reserve(1024);

    // Latency pass.
    {
        OrderBook book(1 << 21);
        for (const auto& op : sc.warmup) apply(book, op, trades);

        std::map<OpKind, std::vector<std::uint32_t>> samples;
        std::vector<std::uint32_t>                   all;
        all.reserve(sc.ops.size());
        for (const auto& op : sc.ops) {
            const auto t0 = Clock::now();
            res.trades += apply(book, op, trades);
            const auto t1 = Clock::now();
            do_not_optimize(trades);
            const auto ns = static_cast<std::uint32_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
            samples[op.kind].push_back(ns);
            all.push_back(ns);
        }
        for (auto& [k, v] : samples) res.by_kind[k] = summarise(v);
        res.all = summarise(all);
    }

    // Throughput pass: same stream, fresh book, no per-op clocks.
    {
        OrderBook book(1 << 21);
        for (const auto& op : sc.warmup) apply(book, op, trades);
        std::size_t sink = 0;
        const auto  t0   = Clock::now();
        for (const auto& op : sc.ops) sink += apply(book, op, trades);
        const auto t1 = Clock::now();
        do_not_optimize(sink);
        const double secs = std::chrono::duration<double>(t1 - t0).count();
        res.ops_per_sec   = static_cast<double>(sc.ops.size()) / secs;
    }
    return res;
}

void print_row(const char* label, const Stats& s) {
    std::printf("  %-16s %10zu %8.0f %8.0f %8.0f %8.0f %9.0f %10.0f\n", label, s.count, s.mean,
                s.p50, s.p90, s.p99, s.p999, s.max);
}

}  // namespace

int main(int argc, char** argv) {
    std::size_t   n    = 1'000'000;
    std::uint64_t seed = 42;
    std::string   csv;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--ops") && i + 1 < argc) n = std::strtoull(argv[++i], nullptr, 10);
        else if (!std::strcmp(argv[i], "--seed") && i + 1 < argc) seed = std::strtoull(argv[++i], nullptr, 10);
        else if (!std::strcmp(argv[i], "--csv") && i + 1 < argc) csv = argv[++i];
        else {
            std::fprintf(stderr, "usage: %s [--ops N] [--seed S] [--csv path]\n", argv[0]);
            return 2;
        }
    }

    std::printf("Order book latency benchmark  (%zu ops per scenario, seed %llu)\n", n,
                static_cast<unsigned long long>(seed));
    const double overhead = timer_overhead_ns();
    std::printf("Clock read overhead (median, included in per-op numbers): %.0f ns\n\n", overhead);

    std::vector<Scenario> scenarios;
    scenarios.push_back(make_passive_inserts(n, seed));
    scenarios.push_back(make_cancels(n, seed));
    scenarios.push_back(make_mixed(n, seed));

    std::vector<Result> results;
    for (const auto& sc : scenarios) {
        std::printf("[%s] %s\n", sc.name.c_str(), sc.description.c_str());
        Result r = run(sc);
        std::printf("  %-16s %10s %8s %8s %8s %8s %9s %10s   (latency in ns)\n", "op", "count", "mean",
                    "p50", "p90", "p99", "p99.9", "max");
        for (const auto& [k, st] : r.by_kind) print_row(kind_name(k), st);
        if (r.by_kind.size() > 1) print_row("all", r.all);
        std::printf("  throughput: %.2f M ops/sec   trades: %zu\n\n", r.ops_per_sec / 1e6, r.trades);
        results.push_back(std::move(r));
    }

    if (!csv.empty()) {
        std::ofstream f(csv);
        f << "scenario,op,count,mean_ns,p50_ns,p90_ns,p99_ns,p999_ns,max_ns,throughput_ops_per_sec\n";
        for (const auto& r : results) {
            for (const auto& [k, s] : r.by_kind) {
                f << r.scenario << ',' << kind_name(k) << ',' << s.count << ',' << s.mean << ',' << s.p50
                  << ',' << s.p90 << ',' << s.p99 << ',' << s.p999 << ',' << s.max << ','
                  << r.ops_per_sec << '\n';
            }
        }
        std::printf("Wrote %s\n", csv.c_str());
    }
    return 0;
}

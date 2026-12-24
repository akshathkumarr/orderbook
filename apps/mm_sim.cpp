// Market-making experiments on the matching engine.
//
//   mm_sim run     [--strategy NAME] [--seed N]   one session in detail
//   mm_sim tune    [--sessions N]                 grid search on training seeds
//   mm_sim compare [--sessions N]                 tuned strategies on unseen seeds
//   mm_sim sweep   spread|latency|informed [--sessions N]   CSV on stdout

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "lob/sim/simulator.hpp"

using namespace lob::sim;

namespace {

constexpr std::uint64_t kTrainSeed = 1;
constexpr std::uint64_t kTestSeed  = 1'000'000;  // far away from any training seed

// Chosen by `mm_sim tune`.
constexpr double kFixedHalf = 2.0;
constexpr double kSkewHalf  = 1.5;
constexpr double kSkew      = 0.10;
constexpr double kGamma     = 0.005;
constexpr double kKappa     = 0.6;

struct Stats {
    double mean = 0.0, sd = 0.0, se = 0.0;
    double ratio() const { return sd > 0.0 ? mean / sd : 0.0; }
};

Stats stats(const std::vector<double>& x) {
    Stats s;
    if (x.empty()) return s;
    const auto n = static_cast<double>(x.size());
    for (double v : x) s.mean += v / n;
    for (double v : x) s.sd += (v - s.mean) * (v - s.mean);
    s.sd = x.size() > 1 ? std::sqrt(s.sd / (n - 1.0)) : 0.0;
    s.se = s.sd / std::sqrt(n);
    return s;
}

std::vector<Result> sessions(const Strategy& strategy, std::size_t n, std::uint64_t first_seed,
                             const MarketConfig& market = {}, const MakerConfig& maker = {}) {
    std::vector<Result>      out(n);
    std::atomic<std::size_t> next{0};
    const auto work = [&] {
        for (std::size_t i; (i = next.fetch_add(1)) < n;) {
            out[i] = Simulator(market, maker, strategy, first_seed + i).run();
        }
    };
    std::vector<std::thread> pool;
    for (unsigned t = 1; t < std::max(1u, std::thread::hardware_concurrency()); ++t) {
        pool.emplace_back(work);
    }
    work();
    for (auto& t : pool) t.join();
    return out;
}

Stats over(const std::vector<Result>& rs, const std::function<double(const Result&)>& get) {
    std::vector<double> x;
    x.reserve(rs.size());
    for (const Result& r : rs) x.push_back(get(r));
    return stats(x);
}

double pnl(const Result& r) { return r.pnl; }

std::unique_ptr<Strategy> tuned(std::string_view name) {
    if (name == "fixed") return std::make_unique<FixedSpread>(kFixedHalf);
    if (name == "skew") return std::make_unique<InventorySkew>(kSkewHalf, kSkew);
    if (name == "avellaneda-stoikov") return std::make_unique<AvellanedaStoikov>(kGamma, kKappa);
    return nullptr;
}

int run_one(std::string_view name, std::uint64_t seed) {
    const auto strategy = tuned(name);
    if (!strategy) {
        std::fprintf(stderr, "strategies: fixed, skew, avellaneda-stoikov\n");
        return 2;
    }
    Simulator    sim({}, {}, *strategy, seed);
    const Result r = sim.run();
    std::printf("%s, seed %llu, one simulated hour, %llu events\n\n", strategy->name().c_str(),
                static_cast<unsigned long long>(seed), static_cast<unsigned long long>(r.events));
    std::printf("P&L              %10.0f tick-shares\n", r.pnl);
    std::printf("  quote edge     %10.0f   vs true value at each fill\n", r.edge);
    std::printf("  inventory      %10.0f   position x change in value\n", r.inventory_pnl);
    std::printf("  closing        %10.0f   flattening through the book\n", r.closing);
    std::printf("fills            %10llu   (%llu shares, %.1f%% of volume)\n",
                static_cast<unsigned long long>(r.fills),
                static_cast<unsigned long long>(r.volume),
                100.0 * static_cast<double>(r.volume) / static_cast<double>(r.market_volume));
    std::printf("spread vs mid    %10.2f   ticks per share\n", r.spread);
    std::printf("kept vs value    %10.2f   at the fill, %.2f ten seconds later\n", r.markout_0,
                r.markout_10);
    std::printf("max drawdown     %10.0f\n", r.max_drawdown);
    std::printf("position         %10.1f   RMS, %lld at most\n", r.rms_position,
                static_cast<long long>(r.max_abs_position));
    return 0;
}

int tune(std::size_t n) {
    const auto search = [n](const char* what, const auto& candidates) {
        std::printf("%s\n", what);
        std::string best;
        double      best_ratio = -1e9;
        for (const auto& [label, strategy] : candidates) {
            const Stats s = over(sessions(*strategy, n, kTrainSeed), pnl);
            if (s.ratio() > best_ratio) {
                best_ratio = s.ratio();
                best       = label;
            }
            std::printf("  %-28s mean %7.0f  sd %6.0f  mean/sd %5.2f\n", label.c_str(), s.mean, s.sd,
                        s.ratio());
        }
        std::printf("  best mean/sd: %s\n", best.c_str());
    };
    using Candidates = std::vector<std::pair<std::string, std::unique_ptr<Strategy>>>;
    char buf[64];

    Candidates fixed, skew, as;
    for (double h : {1.0, 1.5, 2.0, 2.5, 3.0}) {
        std::snprintf(buf, sizeof buf, "half=%.1f", h);
        fixed.emplace_back(buf, std::make_unique<FixedSpread>(h));
    }
    for (double h : {1.0, 1.5, 2.0}) {
        for (double k : {0.02, 0.05, 0.1, 0.2, 0.4}) {
            std::snprintf(buf, sizeof buf, "half=%.1f skew=%.2f", h, k);
            skew.emplace_back(buf, std::make_unique<InventorySkew>(h, k));
        }
    }
    for (double g : {0.0005, 0.001, 0.002, 0.005, 0.01}) {
        for (double k : {0.5, 0.6, 0.8, 1.2, 2.0}) {
            std::snprintf(buf, sizeof buf, "gamma=%.4f kappa=%.1f", g, k);
            as.emplace_back(buf, std::make_unique<AvellanedaStoikov>(g, k));
        }
    }
    search("fixed", fixed);
    search("skew", skew);
    search("avellaneda-stoikov", as);
    return 0;
}

int compare(std::size_t n) {
    std::printf("%zu one-hour sessions per strategy, on seeds not used for tuning.\n", n);
    std::printf("P&L in tick-shares, +/- is the standard error of the mean.\n\n");
    std::printf("| Strategy | Mean P&L | Std dev | Mean / std dev | Losing sessions | RMS position "
                "| Avg max drawdown | Spread vs mid | Kept vs value |\n");
    std::printf("|---|---|---|---|---|---|---|---|---|\n");
    std::vector<std::vector<Result>> all;
    for (const char* name : {"fixed", "skew", "avellaneda-stoikov"}) {
        all.push_back(sessions(*tuned(name), n, kTestSeed));
        const auto& rs = all.back();
        const Stats p  = over(rs, pnl);
        std::printf(
            "| %s | %.0f ± %.0f | %.0f | %.2f | %.1f%% | %.0f | %.0f | %.2f | %.2f |\n", name,
            p.mean, p.se, p.sd, p.ratio(),
            100.0 * over(rs, [](const Result& r) { return r.pnl < 0 ? 1.0 : 0.0; }).mean,
            over(rs, [](const Result& r) { return r.rms_position; }).mean,
            over(rs, [](const Result& r) { return r.max_drawdown; }).mean,
            over(rs, [](const Result& r) { return r.spread; }).mean,
            over(rs, [](const Result& r) { return r.markout_10; }).mean);
    }
    std::printf("\nPaired difference in mean P&L against fixed, same seeds:\n");
    for (std::size_t s = 1; s < all.size(); ++s) {
        std::vector<double> d;
        for (std::size_t i = 0; i < n; ++i) d.push_back(all[s][i].pnl - all[0][i].pnl);
        const Stats st = stats(d);
        std::printf("  %-20s %+.0f ± %.0f\n", s == 1 ? "skew" : "avellaneda-stoikov", st.mean,
                    st.se);
    }
    return 0;
}

int sweep(std::string_view what, std::size_t n) {
    std::printf("sweep,x,strategy,mean_pnl,se,sd,spread,markout,fills\n");
    const auto row = [&](double x, const Strategy& s, const MarketConfig& market,
                         const MakerConfig& maker) {
        const auto  rs = sessions(s, n, kTestSeed, market, maker);
        const Stats p  = over(rs, pnl);
        // Average per share across sessions, weighted by volume, so quiet sessions
        // with a handful of fills do not dominate.
        double volume = 0.0, spread = 0.0, markout = 0.0;
        for (const Result& r : rs) {
            const auto v = static_cast<double>(r.volume);
            volume += v;
            spread += v * r.spread;
            markout += v * r.markout_10;
        }
        const double d = std::max(volume, 1.0);
        std::printf("%.*s,%g,%s,%.1f,%.1f,%.1f,%.3f,%.3f,%.1f\n", static_cast<int>(what.size()),
                    what.data(), x, s.name().c_str(), p.mean, p.se, p.sd, spread / d, markout / d,
                    over(rs, [](const Result& r) { return static_cast<double>(r.fills); }).mean);
    };
    if (what == "spread") {
        for (double h : {0.5, 1.0, 1.5, 2.0, 2.5, 3.0, 3.5, 4.0}) {
            row(h, InventorySkew(h, kSkew), {}, {});
        }
    } else if (what == "latency") {
        for (double ms : {0.0, 1.0, 5.0, 20.0, 50.0, 100.0, 200.0, 500.0, 1000.0}) {
            MakerConfig maker;
            maker.latency = ms / 1000.0;
            for (const char* name : {"fixed", "skew", "avellaneda-stoikov"}) {
                row(ms, *tuned(name), {}, maker);
            }
        }
    } else if (what == "informed") {
        for (double rate : {0.0, 0.5, 1.0, 2.0, 5.0, 10.0, 20.0}) {
            MarketConfig market;
            market.informed_rate = rate;
            for (const char* name : {"fixed", "skew", "avellaneda-stoikov"}) {
                row(rate, *tuned(name), market, {});
            }
        }
    } else {
        std::fprintf(stderr, "sweeps: spread, latency, informed\n");
        return 2;
    }
    return 0;
}

int usage() {
    std::fprintf(stderr,
                 "usage: mm_sim run     [--strategy fixed|skew|avellaneda-stoikov] [--seed N]\n"
                 "       mm_sim tune    [--sessions N]\n"
                 "       mm_sim compare [--sessions N]\n"
                 "       mm_sim sweep   spread|latency|informed [--sessions N]\n");
    return 2;
}

}  // namespace

int main(int argc, char** argv) {
    const std::vector<std::string> args(argv + 1, argv + argc);
    if (args.empty()) return usage();

    std::string   strategy = "skew", target;
    std::uint64_t seed     = 1;
    std::size_t   n        = 200;
    for (std::size_t i = 1; i < args.size(); ++i) {
        const bool has_value = i + 1 < args.size();
        if (args[i] == "--strategy" && has_value) {
            strategy = args[++i];
        } else if (args[i] == "--seed" && has_value) {
            seed = std::strtoull(args[++i].c_str(), nullptr, 10);
        } else if (args[i] == "--sessions" && has_value) {
            n = std::strtoull(args[++i].c_str(), nullptr, 10);
        } else if (target.empty() && args[i][0] != '-') {
            target = args[i];
        } else {
            return usage();
        }
    }
    if (n == 0) return usage();
    if (args[0] == "run") return run_one(strategy, seed);
    if (args[0] == "tune") return tune(n);
    if (args[0] == "compare") return compare(n);
    if (args[0] == "sweep") return sweep(target, n);
    return usage();
}

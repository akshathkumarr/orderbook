// Differential testing: drive the real OrderBook and a deliberately naive
// reference implementation with the same random order flow, and require
// identical trades, results and book depth after every single operation.
//
// The reference model is a flat vector scanned linearly. It is far too slow
// for production but simple enough to be obviously correct, which makes it a
// good oracle for the optimised structures (maps, intrusive lists, pool).

#include <gtest/gtest.h>

#include <algorithm>
#include <map>
#include <random>

#include "lob/order_book.hpp"

using namespace lob;

namespace {

class ReferenceBook {
public:
    ExecResult submit(const OrderRequest& req, std::vector<Trade>& trades) {
        if (req.qty == 0) return {RejectReason::InvalidQuantity};
        if (req.type == OrderType::Limit && req.price <= 0) return {RejectReason::InvalidPrice};
        if (find(req.id) != orders_.end()) return {RejectReason::DuplicateOrderId};

        if (req.tif == TimeInForce::FOK) {
            Quantity available = 0;
            for (const auto& o : orders_) {
                if (o.side != req.side && crosses(req, o.price)) available += o.qty;
            }
            if (available < req.qty) return {RejectReason::FokNotFillable};
        }

        Quantity remaining = req.qty;
        while (remaining > 0) {
            auto best = orders_.end();
            for (auto it = orders_.begin(); it != orders_.end(); ++it) {
                if (it->side == req.side || !crosses(req, it->price)) continue;
                if (best == orders_.end() || better(*it, *best)) best = it;
            }
            if (best == orders_.end()) break;

            const Quantity fill = std::min(remaining, best->qty);
            trades.push_back({req.id, best->id, req.side, best->price, fill});
            remaining -= fill;
            best->qty -= fill;
            if (best->qty == 0) orders_.erase(best);
        }

        ExecResult r{RejectReason::None, req.qty - remaining, 0};
        if (remaining > 0 && req.type == OrderType::Limit && req.tif == TimeInForce::GTC) {
            orders_.push_back({req.id, req.side, req.price, remaining, seq_++});
            r.rested = remaining;
        }
        return r;
    }

    bool cancel(OrderId id) {
        auto it = find(id);
        if (it == orders_.end()) return false;
        orders_.erase(it);
        return true;
    }

    ExecResult modify(OrderId id, Price price, Quantity qty, std::vector<Trade>& trades) {
        auto it = find(id);
        if (it == orders_.end()) return {RejectReason::UnknownOrder};
        if (price <= 0) return {RejectReason::InvalidPrice};
        if (qty == 0) {
            orders_.erase(it);
            return {};
        }
        if (price == it->price && qty <= it->qty) {
            it->qty = qty;
            return {RejectReason::None, 0, qty};
        }
        const Side side = it->side;
        orders_.erase(it);
        return submit({id, side, OrderType::Limit, TimeInForce::GTC, price, qty}, trades);
    }

    std::vector<LevelInfo> depth(Side side) const {
        std::map<Price, LevelInfo> levels;
        for (const auto& o : orders_) {
            if (o.side != side) continue;
            auto& l = levels.try_emplace(o.price, LevelInfo{o.price, 0, 0}).first->second;
            l.qty += o.qty;
            ++l.orders;
        }
        std::vector<LevelInfo> out;
        for (const auto& [_, l] : levels) out.push_back(l);
        if (side == Side::Buy) std::reverse(out.begin(), out.end());
        return out;
    }

    std::vector<OrderId> live_ids() const {
        std::vector<OrderId> ids;
        for (const auto& o : orders_) ids.push_back(o.id);
        return ids;
    }

private:
    struct RefOrder {
        OrderId  id;
        Side     side;
        Price    price;
        Quantity qty;
        SeqNum   seq;
    };

    static bool crosses(const OrderRequest& req, Price resting) {
        if (req.type == OrderType::Market) return true;
        return req.side == Side::Buy ? req.price >= resting : req.price <= resting;
    }

    // Price priority, then time priority.
    static bool better(const RefOrder& a, const RefOrder& b) {
        if (a.price != b.price) return a.side == Side::Sell ? a.price < b.price : a.price > b.price;
        return a.seq < b.seq;
    }

    std::vector<RefOrder>::iterator find(OrderId id) {
        return std::find_if(orders_.begin(), orders_.end(),
                            [id](const RefOrder& o) { return o.id == id; });
    }

    std::vector<RefOrder> orders_;
    SeqNum                seq_ = 0;
};

void run_random_session(std::uint32_t seed, int steps) {
    std::mt19937_64                       rng(seed);
    std::uniform_int_distribution<int>    pct(0, 99);
    std::uniform_int_distribution<Price>  price(95, 105);  // narrow band => lots of crossing
    std::uniform_int_distribution<Quantity> qty(1, 20);

    OrderBook          book(64);  // tiny pool so growth paths are exercised too
    ReferenceBook      ref;
    std::vector<Trade> got, want;
    OrderId            next_id = 1;

    for (int step = 0; step < steps; ++step) {
        got.clear();
        want.clear();
        const int roll = pct(rng);
        auto      live = ref.live_ids();

        if (roll < 55 || live.empty()) {
            OrderRequest r;
            r.id   = next_id++;
            r.side = pct(rng) < 50 ? Side::Buy : Side::Sell;
            const int kind = pct(rng);
            r.type  = kind < 85 ? OrderType::Limit : OrderType::Market;
            r.tif   = kind < 70 ? TimeInForce::GTC : (kind < 85 || kind >= 95) ? TimeInForce::IOC
                                                                               : TimeInForce::FOK;
            r.price = price(rng);
            r.qty   = qty(rng);
            if (pct(rng) < 2) r.qty = 0;                                   // invalid
            if (pct(rng) < 2 && next_id > 2) r.id = next_id - 2;           // maybe duplicate
            const auto a = book.submit(r, got);
            const auto b = ref.submit(r, want);
            ASSERT_EQ(a.reject, b.reject) << "seed " << seed << " step " << step;
            ASSERT_EQ(a.filled, b.filled) << "seed " << seed << " step " << step;
            ASSERT_EQ(a.rested, b.rested) << "seed " << seed << " step " << step;
        } else if (roll < 80) {
            const OrderId id = pct(rng) < 90 ? live[rng() % live.size()] : next_id + 1000;
            ASSERT_EQ(book.cancel(id), ref.cancel(id)) << "seed " << seed << " step " << step;
        } else {
            const OrderId id = live[rng() % live.size()];
            const Price   p  = price(rng);
            const Quantity q = pct(rng) < 10 ? 0 : qty(rng);
            const auto a = book.modify(id, p, q, got);
            const auto b = ref.modify(id, p, q, want);
            ASSERT_EQ(a.reject, b.reject) << "seed " << seed << " step " << step;
            ASSERT_EQ(a.filled, b.filled) << "seed " << seed << " step " << step;
            ASSERT_EQ(a.rested, b.rested) << "seed " << seed << " step " << step;
        }

        ASSERT_EQ(got, want) << "trade mismatch, seed " << seed << " step " << step;
        ASSERT_EQ(book.depth(Side::Buy, 1000), ref.depth(Side::Buy)) << "seed " << seed << " step " << step;
        ASSERT_EQ(book.depth(Side::Sell, 1000), ref.depth(Side::Sell)) << "seed " << seed << " step " << step;
        ASSERT_TRUE(book.check_invariants()) << "seed " << seed << " step " << step;
    }
}

}  // namespace

class Differential : public ::testing::TestWithParam<std::uint32_t> {};

TEST_P(Differential, MatchesReferenceModel) { run_random_session(GetParam(), 5'000); }

INSTANTIATE_TEST_SUITE_P(Seeds, Differential, ::testing::Range<std::uint32_t>(1, 21));

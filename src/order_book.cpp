#include "lob/order_book.hpp"

#include <algorithm>

namespace lob {

namespace {

// Does a taker at `limit` cross a resting level at `level_price`?
constexpr bool crosses(Side taker_side, Price limit, Price level_price) noexcept {
    return taker_side == Side::Buy ? limit >= level_price : limit <= level_price;
}

}  // namespace

OrderBook::OrderBook(std::size_t expected_orders) {
    index_.reserve(expected_orders);
    pool_.reserve(expected_orders);
}

template <typename Levels>
Quantity OrderBook::match(Levels& levels, Side taker_side, OrderType type,
                          Price limit, Quantity qty, OrderId taker_id,
                          std::vector<Trade>& trades) {
    while (qty > 0 && !levels.empty()) {
        auto        it    = levels.begin();
        PriceLevel& level = it->second;
        if (type == OrderType::Limit && !crosses(taker_side, limit, level.price)) {
            break;
        }

        // Walk the queue at this price, oldest first.
        while (qty > 0 && !level.empty()) {
            Order*         maker = level.head;
            const Quantity fill  = std::min(qty, maker->remaining);

            trades.push_back(Trade{taker_id, maker->id, taker_side, level.price, fill});

            qty -= fill;
            maker->remaining -= fill;
            level.total_qty -= fill;

            if (maker->remaining == 0) {
                level.erase(maker);
                index_.erase(maker->id);
                pool_.release(maker);
            }
        }

        if (level.empty()) levels.erase(it);
    }
    return qty;
}

template <typename Levels>
Quantity OrderBook::fillable(const Levels& levels, Side taker_side, OrderType type,
                             Price limit, Quantity wanted) const {
    Quantity available = 0;
    for (const auto& [price, level] : levels) {
        if (type == OrderType::Limit && !crosses(taker_side, limit, price)) break;
        available += level.total_qty;
        if (available >= wanted) break;  // stop early, we only need a yes/no
    }
    return available;
}

ExecResult OrderBook::submit(const OrderRequest& req, std::vector<Trade>& trades) {
    if (req.qty == 0) return {RejectReason::InvalidQuantity};
    if (req.type == OrderType::Limit && req.price <= 0) return {RejectReason::InvalidPrice};
    if (index_.contains(req.id)) return {RejectReason::DuplicateOrderId};

    if (req.tif == TimeInForce::FOK) {
        const Quantity available =
            req.side == Side::Buy
                ? fillable(asks_, req.side, req.type, req.price, req.qty)
                : fillable(bids_, req.side, req.type, req.price, req.qty);
        if (available < req.qty) return {RejectReason::FokNotFillable};
    }

    const Quantity remaining =
        req.side == Side::Buy
            ? match(asks_, req.side, req.type, req.price, req.qty, req.id, trades)
            : match(bids_, req.side, req.type, req.price, req.qty, req.id, trades);

    ExecResult result{RejectReason::None, req.qty - remaining, 0};

    // Only a GTC limit order rests. Market and IOC remainders are cancelled.
    if (remaining > 0 && req.type == OrderType::Limit && req.tif == TimeInForce::GTC) {
        rest(req, remaining);
        result.rested = remaining;
    }
    return result;
}

void OrderBook::rest(const OrderRequest& req, Quantity remaining) {
    Order* o     = pool_.acquire();
    o->id        = req.id;
    o->side      = req.side;
    o->price     = req.price;
    o->remaining = remaining;
    o->seq       = next_seq_++;

    // try_emplace constructs the level only if this price is new.
    PriceLevel& level = req.side == Side::Buy
                            ? bids_.try_emplace(req.price, req.price).first->second
                            : asks_.try_emplace(req.price, req.price).first->second;
    level.push_back(o);
    index_.emplace(req.id, o);
}

void OrderBook::remove_resting(Order* o) {
    PriceLevel* level = o->level;
    const Price price = o->price;
    const Side  side  = o->side;

    level->erase(o);
    index_.erase(o->id);
    pool_.release(o);

    if (level->empty()) {
        if (side == Side::Buy) bids_.erase(price); else asks_.erase(price);
    }
}

bool OrderBook::cancel(OrderId id) {
    auto it = index_.find(id);
    if (it == index_.end()) return false;
    remove_resting(it->second);
    return true;
}

ExecResult OrderBook::modify(OrderId id, Price new_price, Quantity new_qty,
                             std::vector<Trade>& trades) {
    auto it = index_.find(id);
    if (it == index_.end()) return {RejectReason::UnknownOrder};
    if (new_price <= 0) return {RejectReason::InvalidPrice};

    Order* o = it->second;

    if (new_qty == 0) {
        remove_resting(o);
        return {};
    }

    // Size-down at the same price keeps the order's place in the queue.
    if (new_price == o->price && new_qty <= o->remaining) {
        o->level->total_qty -= (o->remaining - new_qty);
        o->remaining = new_qty;
        return {RejectReason::None, 0, new_qty};
    }

    // Otherwise cancel/replace: the order goes to the back of the queue at its
    // new price, and may trade immediately if the new price crosses.
    const Side side = o->side;
    remove_resting(o);
    return submit(OrderRequest{id, side, OrderType::Limit, TimeInForce::GTC, new_price, new_qty},
                  trades);
}

std::optional<Price> OrderBook::best_bid() const {
    if (bids_.empty()) return std::nullopt;
    return bids_.begin()->first;
}

std::optional<Price> OrderBook::best_ask() const {
    if (asks_.empty()) return std::nullopt;
    return asks_.begin()->first;
}

std::optional<Price> OrderBook::spread() const {
    if (bids_.empty() || asks_.empty()) return std::nullopt;
    return asks_.begin()->first - bids_.begin()->first;
}

Quantity OrderBook::volume_at(Side side, Price price) const {
    if (side == Side::Buy) {
        auto it = bids_.find(price);
        return it == bids_.end() ? 0 : it->second.total_qty;
    }
    auto it = asks_.find(price);
    return it == asks_.end() ? 0 : it->second.total_qty;
}

std::vector<LevelInfo> OrderBook::depth(Side side, std::size_t max_levels) const {
    std::vector<LevelInfo> out;
    out.reserve(std::min(max_levels, level_count(side)));
    auto collect = [&](const auto& levels) {
        for (const auto& [price, level] : levels) {
            if (out.size() >= max_levels) break;
            out.push_back({price, level.total_qty, level.count});
        }
    };
    if (side == Side::Buy) collect(bids_); else collect(asks_);
    return out;
}

const Order* OrderBook::find(OrderId id) const {
    auto it = index_.find(id);
    return it == index_.end() ? nullptr : it->second;
}

bool OrderBook::check_invariants() const {
    std::size_t seen = 0;

    auto check_side = [&](const auto& levels, Side side) {
        for (const auto& [price, level] : levels) {
            if (level.price != price || level.empty()) return false;
            Quantity      qty   = 0;
            std::uint32_t count = 0;
            SeqNum        last_seq = 0;
            const Order*  prev  = nullptr;
            for (const Order* o = level.head; o; o = o->next) {
                if (o->prev != prev || o->level != &level) return false;
                if (o->side != side || o->price != price || o->remaining == 0) return false;
                if (prev && o->seq <= last_seq) return false;  // time priority
                auto idx = index_.find(o->id);
                if (idx == index_.end() || idx->second != o) return false;
                qty += o->remaining;
                ++count;
                last_seq = o->seq;
                prev     = o;
            }
            if (level.tail != prev || qty != level.total_qty || count != level.count) {
                return false;
            }
            seen += count;
        }
        return true;
    };

    if (!check_side(bids_, Side::Buy) || !check_side(asks_, Side::Sell)) return false;
    if (seen != index_.size() || pool_.live() != index_.size()) return false;

    // A resting book must never be crossed: the matcher would have traded it.
    if (!bids_.empty() && !asks_.empty() && bids_.begin()->first >= asks_.begin()->first) {
        return false;
    }
    return true;
}

}  // namespace lob

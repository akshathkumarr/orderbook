#pragma once

#include <functional>
#include <map>
#include <optional>
#include <unordered_map>
#include <vector>

#include "lob/order.hpp"
#include "lob/types.hpp"

namespace lob {

// Single-instrument limit order book with price-time priority matching.
//
// Data structures
//   bids_ / asks_  ordered maps of price -> PriceLevel. The best price is
//                  always begin(), so top-of-book is O(1) and inserting a new
//                  price level is O(log L) for L distinct levels.
//   index_         order id -> Order*, for O(1) average cancel and modify.
//   pool_          preallocated Order storage, no malloc on the hot path.
//
// Trades are appended to a caller-owned vector, so a caller that reuses one
// buffer gets zero allocations per order after warm-up.
//
// Not thread safe: a real engine runs one book per core and feeds it from a
// single-producer queue. Locks inside the book would cost more than they save.
class OrderBook {
public:
    explicit OrderBook(std::size_t expected_orders = 1 << 16);

    OrderBook(const OrderBook&)            = delete;
    OrderBook& operator=(const OrderBook&) = delete;

    // Submit a new order. Any resulting trades are appended to `trades`.
    ExecResult submit(const OrderRequest& req, std::vector<Trade>& trades);

    // Remove a resting order. Returns false if the id is not on the book.
    bool cancel(OrderId id);

    // Change a resting order's price and/or quantity (new_qty is the new
    // remaining quantity).
    //  * Same price and smaller quantity: amended in place, keeps time priority.
    //  * Anything else (price change or size increase): cancel/replace, so
    //    the order loses priority and may trade immediately if it now crosses.
    //  * new_qty == 0 is treated as a cancel.
    ExecResult modify(OrderId id, Price new_price, Quantity new_qty,
                      std::vector<Trade>& trades);

    std::optional<Price> best_bid() const;
    std::optional<Price> best_ask() const;
    std::optional<Price> spread() const;

    Quantity volume_at(Side side, Price price) const;
    std::vector<LevelInfo> depth(Side side, std::size_t max_levels) const;

    const Order* find(OrderId id) const;
    std::size_t  order_count() const noexcept { return index_.size(); }
    std::size_t  level_count(Side side) const noexcept {
        return side == Side::Buy ? bids_.size() : asks_.size();
    }
    bool empty() const noexcept { return index_.empty(); }

    // Debug helper: walks every structure and checks they agree with each
    // other (level totals, counts, index, uncrossed book). Used by the tests.
    bool check_invariants() const;

private:
    using BidLevels = std::map<Price, PriceLevel, std::greater<Price>>;
    using AskLevels = std::map<Price, PriceLevel, std::less<Price>>;

    template <typename Levels>
    Quantity match(Levels& levels, Side taker_side, OrderType type, Price limit,
                   Quantity qty, OrderId taker_id, std::vector<Trade>& trades);

    template <typename Levels>
    Quantity fillable(const Levels& levels, Side taker_side, OrderType type,
                      Price limit, Quantity wanted) const;

    void rest(const OrderRequest& req, Quantity remaining);
    void remove_resting(Order* o);

    BidLevels                           bids_;
    AskLevels                           asks_;
    std::unordered_map<OrderId, Order*> index_;
    OrderPool                           pool_;
    SeqNum                              next_seq_ = 0;
};

}  // namespace lob

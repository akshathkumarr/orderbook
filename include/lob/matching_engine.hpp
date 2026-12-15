#pragma once

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "lob/order_book.hpp"

namespace lob {

using SymbolId = std::uint32_t;

// Routes orders to one OrderBook per instrument. Order ids are unique across
// the whole engine, so cancel and modify only need the id, the same way an
// exchange's order-entry protocol works.
class MatchingEngine {
public:
    SymbolId add_symbol(std::string name, std::size_t expected_orders = 1 << 16);

    std::optional<SymbolId> symbol(std::string_view name) const;
    const std::string&      symbol_name(SymbolId id) const { return names_.at(id); }
    std::size_t             symbol_count() const noexcept { return books_.size(); }

    ExecResult submit(SymbolId symbol, const OrderRequest& req, std::vector<Trade>& trades);
    bool       cancel(OrderId id);
    ExecResult modify(OrderId id, Price new_price, Quantity new_qty, std::vector<Trade>& trades);

    const OrderBook& book(SymbolId id) const { return *books_.at(id); }

    std::uint64_t trade_count() const noexcept { return trade_count_; }
    Quantity      traded_volume() const noexcept { return traded_volume_; }

private:
    // Drop routing entries for resting orders that were completely filled.
    void forget_filled(SymbolId symbol, const std::vector<Trade>& trades, std::size_t first);

    std::vector<std::unique_ptr<OrderBook>>   books_;
    std::vector<std::string>                  names_;
    std::unordered_map<std::string, SymbolId> by_name_;
    std::unordered_map<OrderId, SymbolId>     owner_;  // resting order -> its book
    std::uint64_t                             trade_count_   = 0;
    Quantity                                  traded_volume_ = 0;
};

}  // namespace lob

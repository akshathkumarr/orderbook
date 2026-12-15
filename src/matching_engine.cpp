#include "lob/matching_engine.hpp"

#include <stdexcept>

namespace lob {

SymbolId MatchingEngine::add_symbol(std::string name, std::size_t expected_orders) {
    if (by_name_.contains(name)) throw std::invalid_argument("duplicate symbol: " + name);
    const auto id = static_cast<SymbolId>(books_.size());
    books_.push_back(std::make_unique<OrderBook>(expected_orders));
    by_name_.emplace(name, id);
    names_.push_back(std::move(name));
    return id;
}

std::optional<SymbolId> MatchingEngine::symbol(std::string_view name) const {
    auto it = by_name_.find(std::string(name));
    if (it == by_name_.end()) return std::nullopt;
    return it->second;
}

void MatchingEngine::forget_filled(SymbolId symbol, const std::vector<Trade>& trades,
                                   std::size_t first) {
    const OrderBook& b = *books_[symbol];
    for (std::size_t i = first; i < trades.size(); ++i) {
        ++trade_count_;
        traded_volume_ += trades[i].qty;
        if (!b.find(trades[i].maker_id)) owner_.erase(trades[i].maker_id);
    }
}

ExecResult MatchingEngine::submit(SymbolId symbol, const OrderRequest& req,
                                  std::vector<Trade>& trades) {
    if (symbol >= books_.size()) throw std::out_of_range("unknown symbol id");
    if (owner_.contains(req.id)) return {RejectReason::DuplicateOrderId};

    const std::size_t first  = trades.size();
    const ExecResult  result = books_[symbol]->submit(req, trades);
    if (result.rested > 0) owner_.emplace(req.id, symbol);
    forget_filled(symbol, trades, first);
    return result;
}

bool MatchingEngine::cancel(OrderId id) {
    auto it = owner_.find(id);
    if (it == owner_.end()) return false;
    const bool ok = books_[it->second]->cancel(id);
    owner_.erase(it);
    return ok;
}

ExecResult MatchingEngine::modify(OrderId id, Price new_price, Quantity new_qty,
                                  std::vector<Trade>& trades) {
    auto it = owner_.find(id);
    if (it == owner_.end()) return {RejectReason::UnknownOrder};
    const SymbolId symbol = it->second;

    const std::size_t first  = trades.size();
    const ExecResult  result = books_[symbol]->modify(id, new_price, new_qty, trades);
    if (!books_[symbol]->find(id)) owner_.erase(id);  // cancelled or fully filled
    forget_filled(symbol, trades, first);
    return result;
}

}  // namespace lob

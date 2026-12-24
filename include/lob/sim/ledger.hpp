#pragma once

#include <cstdint>

#include "lob/types.hpp"

namespace lob::sim {

// Splits profit into where it came from, marking the position to true value.
//
//   edge       signed distance from true value at the moment of each quote fill
//   inventory  position held x change in true value
//   closing    edge given up when flattening through the book at the end
//
// edge + inventory + closing equals cash + position * value at all times.
class Ledger {
public:
    explicit Ledger(double value) : value_(value) {}

    void mark(double value) {
        inventory_pnl_ += static_cast<double>(position_) * (value - value_);
        value_ = value;
    }

    void fill(Side side, Price price, Quantity qty, bool closing = false) {
        const auto   signed_qty = side == Side::Buy ? static_cast<std::int64_t>(qty)
                                                    : -static_cast<std::int64_t>(qty);
        const double edge = static_cast<double>(signed_qty) * (value_ - static_cast<double>(price));
        (closing ? closing_ : edge_) += edge;
        position_ += signed_qty;
        cash_ -= signed_qty * price;
    }

    std::int64_t position() const noexcept { return position_; }
    std::int64_t cash() const noexcept { return cash_; }
    double       edge() const noexcept { return edge_; }
    double       inventory_pnl() const noexcept { return inventory_pnl_; }
    double       closing() const noexcept { return closing_; }
    double       pnl() const noexcept {
        return static_cast<double>(cash_) + static_cast<double>(position_) * value_;
    }

private:
    double       value_;
    std::int64_t position_      = 0;
    std::int64_t cash_          = 0;  // exact: integer ticks x shares
    double       edge_          = 0.0;
    double       inventory_pnl_ = 0.0;
    double       closing_       = 0.0;
};

}  // namespace lob::sim

#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "lob/types.hpp"

namespace lob::sim {

// What a strategy may see. It never sees the true value, and its own quotes
// are removed from the book first, so it cannot chase itself.
struct MarketView {
    double       time      = 0.0;  // seconds since the open
    double       mid       = 0.0;  // ticks
    double       sigma     = 0.0;  // estimated volatility, ticks per sqrt(second)
    std::int64_t inventory = 0;    // as of the last fill message received
};

struct Quote {
    std::optional<Price> bid;
    std::optional<Price> ask;
};

class Strategy {
public:
    virtual ~Strategy() = default;
    virtual Quote       quote(const MarketView& view) const = 0;
    virtual std::string name() const                        = 0;
};

// Same distance either side of mid, whatever the inventory.
class FixedSpread final : public Strategy {
public:
    explicit FixedSpread(double half_spread) : half_(half_spread) {}
    Quote       quote(const MarketView& view) const override;
    std::string name() const override { return "fixed"; }

private:
    double half_;
};

// Fixed spread, but both quotes slide against the position: when long, quote
// lower to sell sooner and buy later.
class InventorySkew final : public Strategy {
public:
    InventorySkew(double half_spread, double skew_per_share)
        : half_(half_spread), skew_(skew_per_share) {}
    Quote       quote(const MarketView& view) const override;
    std::string name() const override { return "skew"; }

private:
    double half_;
    double skew_;
};

// Avellaneda and Stoikov (2008), "High-frequency trading in a limit order book".
//
//   reservation price  r = mid - q * gamma * sigma^2 * tau
//   half spread        d = gamma * sigma^2 * tau / 2 + ln(1 + gamma / kappa) / gamma
//
// gamma is risk aversion, and kappa is how fast fill probability falls with
// distance from mid. The paper sets tau to the time left in the session. A
// constant tau is used here, so the quotes do not depend on the clock.
class AvellanedaStoikov final : public Strategy {
public:
    AvellanedaStoikov(double gamma, double kappa, double tau = 60.0)
        : gamma_(gamma), kappa_(kappa), tau_(tau) {}
    Quote       quote(const MarketView& view) const override;
    std::string name() const override { return "avellaneda-stoikov"; }

private:
    double gamma_;
    double kappa_;
    double tau_;
};

}  // namespace lob::sim

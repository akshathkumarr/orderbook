#include "lob/sim/strategy.hpp"

#include <cmath>

namespace lob::sim {

namespace {

// Round away from the centre, so rounding never makes a quote tighter than asked.
Quote around(double centre, double half) {
    return {static_cast<Price>(std::floor(centre - half)),
            static_cast<Price>(std::ceil(centre + half))};
}

}  // namespace

Quote FixedSpread::quote(const MarketView& v) const { return around(v.mid, half_); }

Quote InventorySkew::quote(const MarketView& v) const {
    return around(v.mid - skew_ * static_cast<double>(v.inventory), half_);
}

Quote AvellanedaStoikov::quote(const MarketView& v) const {
    const double risk        = gamma_ * v.sigma * v.sigma * tau_;
    const double reservation = v.mid - static_cast<double>(v.inventory) * risk;
    const double half        = risk / 2.0 + std::log1p(gamma_ / kappa_) / gamma_;
    return around(reservation, half);
}

}  // namespace lob::sim

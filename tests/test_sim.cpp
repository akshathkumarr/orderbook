#include <gtest/gtest.h>

#include <cmath>
#include <cstdlib>
#include <vector>

#include "lob/sim/simulator.hpp"

using namespace lob;
using namespace lob::sim;

namespace {

MarketConfig short_market() {
    MarketConfig m;
    m.session = 600.0;
    return m;
}

// A strategy that never quotes, for watching the market on its own.
class Silent final : public Strategy {
public:
    Quote       quote(const MarketView&) const override { return {}; }
    std::string name() const override { return "silent"; }
};

// Bids above any ask, so every quote would trade on arrival.
class Crossing final : public Strategy {
public:
    Quote quote(const MarketView& v) const override {
        return {static_cast<Price>(v.mid) + 50, std::nullopt};
    }
    std::string name() const override { return "crossing"; }
};

// Records what it was shown, and quotes inside everyone else if asked to.
class Spy final : public Strategy {
public:
    explicit Spy(bool quotes) : quotes_(quotes) {}
    Quote quote(const MarketView& v) const override {
        views.push_back(v);
        if (!quotes_) return {};
        return {static_cast<Price>(std::floor(v.mid)) - 1, std::nullopt};
    }
    std::string name() const override { return "spy"; }
    mutable std::vector<MarketView> views;

private:
    bool quotes_;
};

}  // namespace

// ── Random numbers ──────────────────────────────────────────────────────────

TEST(SimRng, SameSeedSameSequenceAndStreamsDiffer) {
    Rng  a(7, 1), b(7, 1), c(7, 2);
    bool all_same_as_c = true;
    for (int i = 0; i < 100; ++i) {
        const auto x = a.next();
        EXPECT_EQ(x, b.next());
        all_same_as_c &= x == c.next();
    }
    EXPECT_FALSE(all_same_as_c);
}

TEST(SimRng, DistributionsHaveTheRightMoments) {
    Rng              rng(42);
    constexpr int    n = 400'000;
    double           e = 0, g = 0, z = 0, z2 = 0;
    for (int i = 0; i < n; ++i) {
        e += rng.exponential(4.0);
        g += static_cast<double>(rng.geometric(3.0));
        const double x = rng.normal();
        z += x;
        z2 += x * x;
    }
    EXPECT_NEAR(e / n, 0.25, 0.003);
    EXPECT_NEAR(g / n, 3.0, 0.04);
    EXPECT_NEAR(z / n, 0.0, 0.01);
    EXPECT_NEAR(z2 / n, 1.0, 0.01);
}

// ── Ledger ──────────────────────────────────────────────────────────────────

TEST(SimLedger, RoundTripByHand) {
    Ledger l(100.0);
    l.fill(Side::Buy, 98, 10);    // 2 ticks of edge x 10
    l.mark(103.0);                // long 10 while value rises 3
    l.fill(Side::Sell, 104, 10);  // 1 tick of edge x 10
    EXPECT_EQ(l.position(), 0);
    EXPECT_EQ(l.cash(), 60);
    EXPECT_DOUBLE_EQ(l.edge(), 30.0);
    EXPECT_DOUBLE_EQ(l.inventory_pnl(), 30.0);
    EXPECT_DOUBLE_EQ(l.pnl(), 60.0);
}

TEST(SimLedger, ShortPositionLosesWhenValueRises) {
    Ledger l(100.0);
    l.fill(Side::Sell, 101, 5);
    l.mark(110.0);
    l.fill(Side::Buy, 111, 5, /*closing=*/true);
    EXPECT_DOUBLE_EQ(l.edge(), 5.0);
    EXPECT_DOUBLE_EQ(l.inventory_pnl(), -50.0);
    EXPECT_DOUBLE_EQ(l.closing(), -5.0);
    EXPECT_EQ(l.cash(), -50);
}

// ── Strategies ──────────────────────────────────────────────────────────────

TEST(SimStrategy, FixedSpreadIgnoresInventory) {
    const FixedSpread s(2.0);
    const Quote       flat = s.quote({0, 100.0, 1.0, 0});
    const Quote       full = s.quote({0, 100.0, 1.0, 100});
    EXPECT_EQ(flat.bid, 98);
    EXPECT_EQ(flat.ask, 102);
    EXPECT_EQ(full.bid, flat.bid);
    EXPECT_EQ(full.ask, flat.ask);
}

TEST(SimStrategy, RoundingNeverTightensTheQuote) {
    const Quote q = FixedSpread(2.0).quote({0, 100.5, 1.0, 0});
    EXPECT_EQ(q.bid, 98);
    EXPECT_EQ(q.ask, 103);
}

TEST(SimStrategy, SkewMovesQuotesAgainstThePosition) {
    const InventorySkew s(2.0, 0.05);
    const Quote         longer  = s.quote({0, 100.0, 1.0, 40});
    const Quote         shorter = s.quote({0, 100.0, 1.0, -40});
    EXPECT_EQ(longer.bid, 96);
    EXPECT_EQ(longer.ask, 100);
    EXPECT_EQ(shorter.bid, 100);
    EXPECT_EQ(shorter.ask, 104);
}

TEST(SimStrategy, AvellanedaStoikovMatchesTheFormula) {
    const double gamma = 0.01, kappa = 0.5, tau = 60.0, sigma = 0.8;
    const Quote  q    = AvellanedaStoikov(gamma, kappa, tau).quote({0, 1000.0, sigma, 20});
    const double risk = gamma * sigma * sigma * tau;
    const double r    = 1000.0 - 20 * risk;
    const double half = risk / 2 + std::log(1 + gamma / kappa) / gamma;
    EXPECT_EQ(q.bid, static_cast<Price>(std::floor(r - half)));
    EXPECT_EQ(q.ask, static_cast<Price>(std::ceil(r + half)));
}

TEST(SimStrategy, AvellanedaStoikovWidensWithVolatility) {
    const AvellanedaStoikov s(0.01, 0.5);
    const Quote             calm = s.quote({0, 1000.0, 0.2, 0});
    const Quote             busy = s.quote({0, 1000.0, 3.0, 0});
    EXPECT_GT(*busy.ask - *busy.bid, *calm.ask - *calm.bid);
}

// ── Whole sessions ──────────────────────────────────────────────────────────

TEST(Simulation, SameSeedGivesTheSameResult) {
    const InventorySkew s(2.0, 0.05);
    const Result        a = Simulator(short_market(), {}, s, 3).run();
    const Result        b = Simulator(short_market(), {}, s, 3).run();
    const Result        c = Simulator(short_market(), {}, s, 4).run();
    EXPECT_EQ(a.pnl, b.pnl);
    EXPECT_EQ(a.fills, b.fills);
    EXPECT_EQ(a.events, b.events);
    EXPECT_NE(a.pnl, c.pnl);
}

class SimSeeds : public ::testing::TestWithParam<std::uint64_t> {};

TEST_P(SimSeeds, ProfitAddsUpAndBookStaysValid) {
    const FixedSpread tight(1.0);  // trades a lot, so it stresses the accounting
    Simulator         sim(short_market(), {}, tight, GetParam());
    const Result      r = sim.run();
    ASSERT_GT(r.fills, 50u);
    EXPECT_NEAR(r.pnl, r.edge + r.inventory_pnl + r.closing, 1e-6 * (1 + std::abs(r.pnl)));
    EXPECT_EQ(r.final_position, 0);
    // Once flat, profit is pure cash, and cash is a whole number of tick-shares.
    EXPECT_EQ(r.pnl, std::round(r.pnl));
    EXPECT_LE(r.volume, r.market_volume);
    EXPECT_TRUE(sim.book().check_invariants());
}

TEST_P(SimSeeds, PositionLimitHoldsWithoutLatency) {
    MakerConfig maker;
    maker.latency      = 0.0;
    maker.max_position = 30;
    const Result r     = Simulator(short_market(), maker, FixedSpread(1.0), GetParam()).run();
    EXPECT_GT(r.fills, 0u);
    // One order can fill in pieces between decisions, but it was sized to fit the
    // room left when it was sent, and is trimmed at the next decision. So the
    // overshoot is at most one quote.
    EXPECT_LE(r.max_abs_position, maker.max_position + static_cast<int>(maker.quote_size));
}

INSTANTIATE_TEST_SUITE_P(Seeds, SimSeeds, ::testing::Range<std::uint64_t>(1, 11));

TEST(Simulation, NoQuotesMeansNoProfitAndNoFills) {
    const Result r = Simulator(short_market(), {}, Silent{}, 1).run();
    EXPECT_EQ(r.fills, 0u);
    EXPECT_EQ(r.pnl, 0.0);
    EXPECT_GT(r.market_volume, 0u);
}

TEST(Simulation, QuotesThatWouldCrossAreRejected) {
    const Result r = Simulator(short_market(), {}, Crossing{}, 1).run();
    EXPECT_GT(r.rejected, 1000u);
    EXPECT_EQ(r.fills, 0u);
}

TEST(Simulation, StrategyDoesNotSeeItsOwnQuotes) {
    // With nobody trading, quoting cannot change what others do. So a strategy that
    // quotes must be shown exactly the same mids as one that only watches. Quoting
    // one-sidedly would shift the mid at once if our own orders were counted.
    MarketConfig quiet  = short_market();
    quiet.noise_rate    = 0.0;
    quiet.informed_rate = 0.0;
    quiet.sigma_calm    = 0.0;
    quiet.sigma_busy    = 0.0;
    quiet.jump_rate     = 0.0;
    const Spy quoting(true), watching(false);
    ASSERT_EQ(Simulator(quiet, {}, quoting, 5).run().fills, 0u);
    Simulator(quiet, {}, watching, 5).run();
    ASSERT_GT(quoting.views.size(), 1000u);
    ASSERT_EQ(quoting.views.size(), watching.views.size());
    for (std::size_t i = 0; i < quoting.views.size(); ++i) {
        ASSERT_EQ(quoting.views[i].mid, watching.views[i].mid) << "decision " << i;
    }
}

TEST(Simulation, InformedTradersCostTheMakerMoney) {
    const FixedSpread s(1.0);
    MarketConfig      none = short_market(), many = short_market();
    none.informed_rate = 0.0;
    many.informed_rate = 10.0;
    double without = 0, with = 0;
    for (std::uint64_t seed = 1; seed <= 10; ++seed) {
        without += Simulator(none, {}, s, seed).run().pnl;
        with += Simulator(many, {}, s, seed).run().pnl;
    }
    EXPECT_GT(without, 0.0);
    EXPECT_LT(with, 0.0);
}

TEST(Simulation, SkewCarriesLessInventory) {
    double fixed = 0, skewed = 0;
    for (std::uint64_t seed = 1; seed <= 10; ++seed) {
        fixed += Simulator(short_market(), {}, FixedSpread(2.0), seed).run().rms_position;
        skewed += Simulator(short_market(), {}, InventorySkew(2.0, 0.05), seed).run().rms_position;
    }
    EXPECT_LT(skewed, 0.5 * fixed);
}

#pragma once

#include <cstdint>
#include <optional>
#include <queue>
#include <unordered_set>
#include <vector>

#include "lob/order_book.hpp"
#include "lob/sim/ledger.hpp"
#include "lob/sim/random.hpp"
#include "lob/sim/strategy.hpp"

namespace lob::sim {

// All prices are in ticks, times in seconds, rates per second.
struct MarketConfig {
    double session     = 3600.0;
    double start_value = 10'000.0;

    // True value: a random walk that switches between calm and busy, plus jumps.
    double value_step      = 0.1;
    double sigma_calm      = 0.4;
    double sigma_busy      = 1.2;
    double regime_mean     = 300.0;
    double jump_rate       = 1.0 / 30.0;
    double jump_sigma      = 5.0;

    // Other market makers. They quote around a slightly old value.
    double maker_rate      = 20.0;
    double maker_lifetime  = 8.0;
    double maker_delay     = 1.0;
    Price  maker_min_dist  = 2;
    double maker_mean_dist = 4.0;

    // Noise traders pick a side at random. Informed traders know the true value
    // and trade only when a resting quote is wrong by more than their threshold.
    double noise_rate       = 1.0;
    double informed_rate    = 5.0;
    double informed_edge    = 0.5;
    double mean_order_size  = 8.0;
};

struct MakerConfig {
    double       latency        = 0.005;  // one way: quote to exchange, fill to strategy
    double       quote_interval = 0.1;
    Quantity     quote_size     = 10;
    std::int64_t max_position   = 100;
};

struct Result {
    double pnl           = 0.0;  // tick-shares, after flattening
    double edge          = 0.0;
    double inventory_pnl = 0.0;
    double closing       = 0.0;
    double max_drawdown  = 0.0;
    double rms_position  = 0.0;
    std::int64_t max_abs_position = 0;
    std::int64_t final_position   = 0;  // non-zero only if the book was too thin to flatten

    std::uint64_t fills    = 0;
    Quantity      volume   = 0;
    Quantity      market_volume = 0;  // every share traded in the session
    std::uint64_t rejected = 0;  // post-only quotes that would have crossed on arrival

    // Ticks per share, averaged over our fills. `spread` is the distance from the mid
    // the strategy last saw: what it appeared to earn. The markouts are what it had
    // really earned against true value, at the fill and 10 s later.
    double spread     = 0.0;
    double markout_0  = 0.0;
    double markout_10 = 0.0;

    std::uint64_t events = 0;
};

// Event-driven session on the real matching engine. Our quotes wait in the same
// price-time queues as everyone else's, so queue position is simulated, not
// assumed.
class Simulator {
public:
    Simulator(const MarketConfig& market, const MakerConfig& maker, const Strategy& strategy,
              std::uint64_t seed);

    Result run();

    const OrderBook& book() const noexcept { return book_; }

private:
    enum class Kind : std::uint8_t {
        ValueStep, MakerAdd, MakerCancel, Noise, Informed, Decide, QuoteArrives, FillArrives,
    };
    struct Event {
        double        time;
        std::uint64_t seq;  // ties run in the order they were scheduled
        Kind          kind;
        OrderId       order    = 0;
        std::int64_t  position = 0;
        Quote         quote    = {};
        Quantity      bid_qty  = 0;
        Quantity      ask_qty  = 0;
    };
    struct Later {
        bool operator()(const Event& a, const Event& b) const noexcept {
            return a.time != b.time ? a.time > b.time : a.seq > b.seq;
        }
    };
    struct Own {
        OrderId id = 0;  // 0 means no live order
    };
    struct Fill {
        double   time;
        Side     side;
        Price    price;
        Quantity qty;
        double   mid;
    };

    void schedule(Event e);
    void step_value();
    void maker_add();
    void noise_trade();
    void informed_trade();
    void decide();
    void apply_quote(const Event& e);
    void place(Side side, std::optional<Price> price, Quantity qty);
    void send(const OrderRequest& req, bool closing = false);
    void flatten();
    void finish();

    std::optional<Price> outside_best(Side side) const;
    double               value_at(double time) const;

    MarketConfig    cfg_;
    MakerConfig     maker_;
    const Strategy& strategy_;
    OrderBook       book_;
    Ledger          ledger_;
    Result          result_;

    Rng value_rng_, regime_rng_, jump_rng_, add_rng_, noise_rng_, informed_rng_;

    std::priority_queue<Event, std::vector<Event>, Later> events_;
    std::uint64_t                                         next_seq_ = 0;
    double                                                now_      = 0.0;
    OrderId                                               next_id_  = 1;

    double              value_;
    bool                busy_        = false;
    double              regime_ends_ = 0.0;
    std::vector<double> path_;  // true value on the value_step grid

    Own                own_[2];  // indexed by Side
    std::int64_t       known_position_ = 0;
    double             variance_;      // EWMA of squared one-second mid changes
    double             mid_           = 0.0;   // outside mid at the last decision
    double             last_mid_      = 0.0;   // outside mid at the last volatility sample
    double             last_mid_time_ = -1.0;
    double             peak_          = 0.0;
    double             sum_sq_position_ = 0.0;
    std::vector<Fill>  fills_;
    std::vector<Trade> trades_;
};

}  // namespace lob::sim

#include "lob/sim/simulator.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace lob::sim {

namespace {

constexpr std::size_t idx(Side s) noexcept { return static_cast<std::size_t>(s); }

constexpr double kVolSample = 1.0;   // seconds between volatility samples
constexpr double kVolDecay  = 0.98;  // about 50 samples of memory

}  // namespace

Simulator::Simulator(const MarketConfig& market, const MakerConfig& maker,
                     const Strategy& strategy, std::uint64_t seed)
    : cfg_(market),
      maker_(maker),
      strategy_(strategy),
      book_(4096),
      ledger_(market.start_value),
      value_rng_(seed, 1),
      regime_rng_(seed, 2),
      jump_rng_(seed, 3),
      add_rng_(seed, 4),
      noise_rng_(seed, 5),
      informed_rng_(seed, 6),
      value_(market.start_value),
      variance_(market.sigma_calm * market.sigma_calm) {
    path_.push_back(value_);
    path_.reserve(static_cast<std::size_t>(cfg_.session / cfg_.value_step) + 2);
    regime_ends_ = regime_rng_.exponential(1.0 / cfg_.regime_mean);
}

void Simulator::schedule(Event e) {
    if (e.time > cfg_.session) return;
    e.seq = next_seq_++;
    events_.push(e);
}

Result Simulator::run() {
    // Start with a populated book, so the first decision has a mid to work from.
    const auto initial = static_cast<int>(cfg_.maker_rate * cfg_.maker_lifetime);
    for (int i = 0; i < initial; ++i) maker_add();

    schedule({.time = cfg_.value_step, .seq = 0, .kind = Kind::ValueStep});
    schedule({.time = add_rng_.exponential(cfg_.maker_rate), .seq = 0, .kind = Kind::MakerAdd});
    if (cfg_.noise_rate > 0)
        schedule({.time = noise_rng_.exponential(cfg_.noise_rate), .seq = 0, .kind = Kind::Noise});
    if (cfg_.informed_rate > 0)
        schedule({.time = informed_rng_.exponential(cfg_.informed_rate), .seq = 0,
                  .kind = Kind::Informed});
    schedule({.time = 0.0, .seq = 0, .kind = Kind::Decide});

    while (!events_.empty()) {
        const Event e = events_.top();
        events_.pop();
        now_ = e.time;
        ++result_.events;
        switch (e.kind) {
            case Kind::ValueStep:
                step_value();
                // Multiply instead of adding up steps, so the grid does not drift.
                schedule({.time = static_cast<double>(path_.size()) * cfg_.value_step, .seq = 0,
                          .kind = Kind::ValueStep});
                break;
            case Kind::MakerAdd:
                maker_add();
                schedule({.time = now_ + add_rng_.exponential(cfg_.maker_rate), .seq = 0,
                          .kind = Kind::MakerAdd});
                break;
            case Kind::MakerCancel:
                book_.cancel(e.order);  // false if it already traded, which is fine
                break;
            case Kind::Noise:
                noise_trade();
                schedule({.time = now_ + noise_rng_.exponential(cfg_.noise_rate), .seq = 0,
                          .kind = Kind::Noise});
                break;
            case Kind::Informed:
                informed_trade();
                schedule({.time = now_ + informed_rng_.exponential(cfg_.informed_rate), .seq = 0,
                          .kind = Kind::Informed});
                break;
            case Kind::Decide:
                decide();
                schedule({.time = now_ + maker_.quote_interval, .seq = 0, .kind = Kind::Decide});
                break;
            case Kind::QuoteArrives:
                apply_quote(e);
                break;
            case Kind::FillArrives:
                known_position_ += e.position;
                break;
        }
    }
    finish();
    return result_;
}

void Simulator::step_value() {
    if (now_ >= regime_ends_) {
        busy_        = !busy_;
        regime_ends_ = now_ + regime_rng_.exponential(1.0 / cfg_.regime_mean);
    }
    const double sigma = busy_ ? cfg_.sigma_busy : cfg_.sigma_calm;
    value_ += sigma * std::sqrt(cfg_.value_step) * value_rng_.normal();

    // Draw both numbers every step, so the path does not depend on earlier jumps.
    const bool   jump = jump_rng_.coin(cfg_.jump_rate * cfg_.value_step);
    const double size = cfg_.jump_sigma * jump_rng_.normal();
    if (jump) value_ += size;
    value_ = std::max(value_, 100.0);

    path_.push_back(value_);
    ledger_.mark(value_);
    const double pnl     = ledger_.pnl();
    peak_                = std::max(peak_, pnl);
    result_.max_drawdown = std::max(result_.max_drawdown, peak_ - pnl);
    const auto position  = static_cast<double>(ledger_.position());
    sum_sq_position_ += position * position;
}

double Simulator::value_at(double time) const {
    const auto i = static_cast<std::size_t>(std::max(0.0, time) / cfg_.value_step + 1e-9);
    return path_[std::min(i, path_.size() - 1)];
}

void Simulator::maker_add() {
    const Side   side     = add_rng_.coin() ? Side::Buy : Side::Sell;
    const auto   extra    = static_cast<Price>(add_rng_.geometric(cfg_.maker_mean_dist));
    const auto   qty      = 1 + add_rng_.geometric(cfg_.mean_order_size - 1.0);
    const double lifetime = add_rng_.exponential(1.0 / cfg_.maker_lifetime);
    const double believed = value_at(now_ - cfg_.maker_delay);
    const Price  dist     = cfg_.maker_min_dist + extra;
    const Price  price    = side == Side::Buy ? static_cast<Price>(std::floor(believed)) - dist
                                              : static_cast<Price>(std::ceil(believed)) + dist;
    const OrderId id = next_id_++;
    send({id, side, OrderType::Limit, TimeInForce::GTC, price, qty});
    schedule({.time = now_ + lifetime, .seq = 0, .kind = Kind::MakerCancel, .order = id});
}

void Simulator::noise_trade() {
    const Side side = noise_rng_.coin() ? Side::Buy : Side::Sell;
    const auto qty  = 1 + noise_rng_.geometric(cfg_.mean_order_size - 1.0);
    send({next_id_++, side, OrderType::Market, TimeInForce::IOC, 0, qty});
}

void Simulator::informed_trade() {
    const auto  qty       = 1 + informed_rng_.geometric(cfg_.mean_order_size - 1.0);
    const Price buy_below = static_cast<Price>(std::floor(value_ - cfg_.informed_edge));
    const Price sell_above = static_cast<Price>(std::ceil(value_ + cfg_.informed_edge));
    const auto  ask       = book_.best_ask();
    const auto  bid       = book_.best_bid();
    if (ask && *ask <= buy_below) {
        send({next_id_++, Side::Buy, OrderType::Limit, TimeInForce::IOC, buy_below, qty});
    } else if (bid && *bid >= sell_above) {
        send({next_id_++, Side::Sell, OrderType::Limit, TimeInForce::IOC, sell_above, qty});
    }
}

// Best price from anyone but us. We have at most one order a side, so if it is
// alone on the top level, the next level is the answer.
std::optional<Price> Simulator::outside_best(Side side) const {
    const Order* own = own_[idx(side)].id ? book_.find(own_[idx(side)].id) : nullptr;
    for (const LevelInfo& level : book_.depth(side, 2)) {
        if (own && own->price == level.price && own->remaining == level.qty) continue;
        return level.price;
    }
    return std::nullopt;
}

void Simulator::decide() {
    const auto bid = outside_best(Side::Buy);
    const auto ask = outside_best(Side::Sell);

    Event e{.time = now_ + maker_.latency, .seq = 0, .kind = Kind::QuoteArrives};
    if (bid && ask) {  // with one side empty there is no mid, so pull both quotes
        const double mid = static_cast<double>(*bid + *ask) / 2.0;
        mid_             = mid;
        if (last_mid_time_ < 0.0) {
            last_mid_      = mid;
            last_mid_time_ = now_;
        } else if (now_ - last_mid_time_ >= kVolSample - 1e-9) {
            const double change = mid - last_mid_;
            variance_ = kVolDecay * variance_ +
                        (1.0 - kVolDecay) * change * change / (now_ - last_mid_time_);
            last_mid_      = mid;
            last_mid_time_ = now_;
        }
        e.quote = strategy_.quote({now_, mid, std::sqrt(variance_), known_position_});

        // Shrink a quote that could push the position past its limit.
        const auto room = [&](std::int64_t r) {
            return static_cast<Quantity>(
                std::clamp<std::int64_t>(r, 0, static_cast<std::int64_t>(maker_.quote_size)));
        };
        e.bid_qty = room(maker_.max_position - known_position_);
        e.ask_qty = room(maker_.max_position + known_position_);
    }
    schedule(e);
}

void Simulator::apply_quote(const Event& e) {
    // Cancel moving quotes first, so our new bid cannot meet our own old ask.
    const auto drop_if_moved = [&](Side side, std::optional<Price> price, Quantity qty) {
        Own&         own  = own_[idx(side)];
        const Order* live = own.id ? book_.find(own.id) : nullptr;
        if (live && (!price || qty == 0 || live->price != *price)) {
            book_.cancel(own.id);
            live = nullptr;
        }
        if (!live) own.id = 0;
    };
    drop_if_moved(Side::Buy, e.quote.bid, e.bid_qty);
    drop_if_moved(Side::Sell, e.quote.ask, e.ask_qty);
    place(Side::Buy, e.quote.bid, e.bid_qty);
    place(Side::Sell, e.quote.ask, e.ask_qty);
}

void Simulator::place(Side side, std::optional<Price> price, Quantity qty) {
    if (!price || *price <= 0 || qty == 0) return;
    Own& own = own_[idx(side)];
    if (own.id) {
        // Same price. Keep our place in the queue: only ever reduce the size.
        if (book_.find(own.id)->remaining > qty) {
            trades_.clear();
            book_.modify(own.id, *price, qty, trades_);
        }
        return;
    }
    // Post-only: a quote that would trade on arrival is rejected instead.
    const auto other = side == Side::Buy ? book_.best_ask() : book_.best_bid();
    if (other && (side == Side::Buy ? *price >= *other : *price <= *other)) {
        ++result_.rejected;
        return;
    }
    own.id = next_id_++;
    send({own.id, side, OrderType::Limit, TimeInForce::GTC, *price, qty});
}

void Simulator::send(const OrderRequest& req, bool closing) {
    trades_.clear();
    book_.submit(req, trades_);
    for (const Trade& t : trades_) {
        result_.market_volume += t.qty;
        if (closing) {
            ledger_.fill(req.side, t.price, t.qty, true);
            continue;
        }
        const Side maker_side = opposite(t.taker_side);
        if (own_[idx(maker_side)].id != t.maker_id) continue;
        ledger_.fill(maker_side, t.price, t.qty);
        fills_.push_back({now_, maker_side, t.price, t.qty, mid_});
        result_.max_abs_position =
            std::max(result_.max_abs_position, std::abs(ledger_.position()));
        const auto change = static_cast<std::int64_t>(t.qty) * (maker_side == Side::Buy ? 1 : -1);
        schedule({.time = now_ + maker_.latency, .seq = 0, .kind = Kind::FillArrives,
                  .position = change});
    }
}

// Close the position with a market order, so the cost of getting out is real.
void Simulator::flatten() {
    for (Own& own : own_) {
        if (own.id) book_.cancel(own.id);
        own.id = 0;
    }
    const std::int64_t position = ledger_.position();
    if (position == 0) return;
    send({next_id_++, position > 0 ? Side::Sell : Side::Buy, OrderType::Market, TimeInForce::IOC,
          0, static_cast<Quantity>(std::abs(position))},
         true);
}

void Simulator::finish() {
    now_ = cfg_.session;
    flatten();

    double spread = 0.0, m0 = 0.0, m10 = 0.0;
    for (const Fill& f : fills_) {
        const double q = static_cast<double>(f.qty) * (f.side == Side::Buy ? 1.0 : -1.0);
        const auto   p = static_cast<double>(f.price);
        spread += q * (f.mid - p);
        m0 += q * (value_at(f.time) - p);
        m10 += q * (value_at(f.time + 10.0) - p);
        result_.volume += f.qty;
    }
    if (result_.volume > 0) {
        const auto v       = static_cast<double>(result_.volume);
        result_.spread     = spread / v;
        result_.markout_0  = m0 / v;
        result_.markout_10 = m10 / v;
    }
    result_.fills          = fills_.size();
    result_.pnl            = ledger_.pnl();
    result_.edge           = ledger_.edge();
    result_.inventory_pnl  = ledger_.inventory_pnl();
    result_.closing        = ledger_.closing();
    result_.final_position = ledger_.position();
    result_.max_drawdown   = std::max(result_.max_drawdown, peak_ - result_.pnl);
    result_.rms_position =
        std::sqrt(sum_sq_position_ / static_cast<double>(std::max<std::size_t>(path_.size() - 1, 1)));
}

}  // namespace lob::sim

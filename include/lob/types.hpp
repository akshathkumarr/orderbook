#pragma once

#include <cstdint>

namespace lob {

// Prices are integer ticks. Floating point prices make equality comparisons
// unreliable and price-level lookups non-deterministic, so every real venue
// and serious engine stores them as integers.
using Price    = std::int64_t;
using Quantity = std::uint64_t;
using OrderId  = std::uint64_t;
using SeqNum   = std::uint64_t;

enum class Side : std::uint8_t { Buy, Sell };

enum class OrderType : std::uint8_t {
    Limit,   // executes at the limit price or better
    Market,  // executes at any price; never rests on the book
};

enum class TimeInForce : std::uint8_t {
    GTC,  // good-til-cancelled: unfilled remainder rests on the book
    IOC,  // immediate-or-cancel: fill what you can, cancel the rest
    FOK,  // fill-or-kill: fill completely right now, or do nothing at all
};

enum class RejectReason : std::uint8_t {
    None,
    DuplicateOrderId,
    InvalidQuantity,
    InvalidPrice,
    FokNotFillable,
    UnknownOrder,
};

constexpr Side opposite(Side s) noexcept {
    return s == Side::Buy ? Side::Sell : Side::Buy;
}

struct OrderRequest {
    OrderId     id    = 0;
    Side        side  = Side::Buy;
    OrderType   type  = OrderType::Limit;
    TimeInForce tif   = TimeInForce::GTC;
    Price       price = 0;  // ignored for market orders
    Quantity    qty   = 0;
};

struct Trade {
    OrderId  taker_id;
    OrderId  maker_id;
    Side     taker_side;
    Price    price;  // always the resting (maker) order's price
    Quantity qty;

    friend bool operator==(const Trade&, const Trade&) = default;
};

struct ExecResult {
    RejectReason reject = RejectReason::None;
    Quantity     filled = 0;  // quantity executed immediately
    Quantity     rested = 0;  // quantity left resting on the book

    bool accepted() const noexcept { return reject == RejectReason::None; }
};

struct LevelInfo {
    Price         price;
    Quantity      qty;
    std::uint32_t orders;

    friend bool operator==(const LevelInfo&, const LevelInfo&) = default;
};

}  // namespace lob

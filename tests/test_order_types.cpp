#include <gtest/gtest.h>

#include "lob/order_book.hpp"

using namespace lob;

namespace {

OrderRequest limit(OrderId id, Side side, Price price, Quantity qty,
                   TimeInForce tif = TimeInForce::GTC) {
    return {id, side, OrderType::Limit, tif, price, qty};
}

OrderRequest market(OrderId id, Side side, Quantity qty, TimeInForce tif = TimeInForce::GTC) {
    return {id, side, OrderType::Market, tif, 0, qty};
}

class OrderTypesTest : public ::testing::Test {
protected:
    void SetUp() override {
        // Asks: 100 x5, 101 x5, 102 x5    Bids: 98 x5, 97 x5
        book.submit(limit(1, Side::Sell, 100, 5), trades);
        book.submit(limit(2, Side::Sell, 101, 5), trades);
        book.submit(limit(3, Side::Sell, 102, 5), trades);
        book.submit(limit(4, Side::Buy, 98, 5), trades);
        book.submit(limit(5, Side::Buy, 97, 5), trades);
        trades.clear();
    }

    OrderBook          book;
    std::vector<Trade> trades;
};

}  // namespace

// ── Market orders ────────────────────────────────────────────────────────────

TEST_F(OrderTypesTest, MarketBuySweepsAsksRegardlessOfPrice) {
    auto r = book.submit(market(10, Side::Buy, 12), trades);
    ASSERT_EQ(trades.size(), 3u);
    EXPECT_EQ(trades[2], (Trade{10, 3, Side::Buy, 102, 2}));
    EXPECT_EQ(r.filled, 12u);
    EXPECT_EQ(book.best_ask(), 102);
    EXPECT_TRUE(book.check_invariants());
}

TEST_F(OrderTypesTest, MarketOrderRemainderIsCancelledNotRested) {
    auto r = book.submit(market(10, Side::Sell, 50), trades);
    EXPECT_EQ(r.filled, 10u);
    EXPECT_EQ(r.rested, 0u);
    EXPECT_FALSE(book.best_bid());
    EXPECT_EQ(book.find(10), nullptr);
    EXPECT_TRUE(book.check_invariants());
}

TEST_F(OrderTypesTest, MarketOrderIntoEmptySideDoesNothing) {
    OrderBook          empty;
    std::vector<Trade> t;
    auto               r = empty.submit(market(1, Side::Buy, 10), t);
    EXPECT_TRUE(r.accepted());
    EXPECT_EQ(r.filled, 0u);
    EXPECT_TRUE(t.empty());
    EXPECT_TRUE(empty.empty());
}

TEST_F(OrderTypesTest, MarketOrderIgnoresPriceField) {
    OrderRequest req = market(10, Side::Buy, 5);
    req.price        = -1;  // would be rejected on a limit order
    EXPECT_TRUE(book.submit(req, trades).accepted());
    EXPECT_EQ(trades.size(), 1u);
}

// ── Immediate-or-cancel ──────────────────────────────────────────────────────

TEST_F(OrderTypesTest, IocFillsWhatItCanAndCancelsTheRest) {
    auto r = book.submit(limit(10, Side::Buy, 101, 20, TimeInForce::IOC), trades);
    EXPECT_EQ(r.filled, 10u);
    EXPECT_EQ(r.rested, 0u);
    EXPECT_EQ(book.best_bid(), 98);  // IOC never rests
    EXPECT_EQ(book.best_ask(), 102);
    EXPECT_TRUE(book.check_invariants());
}

TEST_F(OrderTypesTest, IocThatDoesNotCrossIsAPureNoOp) {
    auto r = book.submit(limit(10, Side::Buy, 99, 5, TimeInForce::IOC), trades);
    EXPECT_TRUE(r.accepted());
    EXPECT_EQ(r.filled, 0u);
    EXPECT_TRUE(trades.empty());
    EXPECT_EQ(book.order_count(), 5u);
}

// ── Fill-or-kill ─────────────────────────────────────────────────────────────

TEST_F(OrderTypesTest, FokFillsCompletelyWhenLiquidityExists) {
    auto r = book.submit(limit(10, Side::Buy, 101, 10, TimeInForce::FOK), trades);
    EXPECT_TRUE(r.accepted());
    EXPECT_EQ(r.filled, 10u);
    EXPECT_EQ(trades.size(), 2u);
    EXPECT_EQ(book.best_ask(), 102);
}

TEST_F(OrderTypesTest, FokRejectsAndLeavesBookUntouched) {
    auto before_asks = book.depth(Side::Sell, 10);
    auto r = book.submit(limit(10, Side::Buy, 101, 11, TimeInForce::FOK), trades);
    EXPECT_EQ(r.reject, RejectReason::FokNotFillable);
    EXPECT_TRUE(trades.empty());
    EXPECT_EQ(book.depth(Side::Sell, 10), before_asks);
    EXPECT_TRUE(book.check_invariants());
}

TEST_F(OrderTypesTest, FokExactlyAtAvailableLiquidity) {
    auto r = book.submit(limit(10, Side::Sell, 97, 10, TimeInForce::FOK), trades);
    EXPECT_TRUE(r.accepted());
    EXPECT_EQ(r.filled, 10u);
    EXPECT_FALSE(book.best_bid());
}

TEST_F(OrderTypesTest, FokMarketOrderChecksWholeSide) {
    EXPECT_EQ(book.submit(market(10, Side::Buy, 16, TimeInForce::FOK), trades).reject,
              RejectReason::FokNotFillable);
    EXPECT_TRUE(book.submit(market(11, Side::Buy, 15, TimeInForce::FOK), trades).accepted());
    EXPECT_FALSE(book.best_ask());
}

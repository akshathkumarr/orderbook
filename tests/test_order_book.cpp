#include <gtest/gtest.h>

#include "lob/order_book.hpp"

using namespace lob;

namespace {

OrderRequest limit(OrderId id, Side side, Price price, Quantity qty) {
    return {id, side, OrderType::Limit, TimeInForce::GTC, price, qty};
}

class OrderBookTest : public ::testing::Test {
protected:
    ExecResult submit(const OrderRequest& r) { return book.submit(r, trades); }

    OrderBook          book;
    std::vector<Trade> trades;
};

}  // namespace

TEST_F(OrderBookTest, EmptyBookHasNoTopOfBook) {
    EXPECT_FALSE(book.best_bid());
    EXPECT_FALSE(book.best_ask());
    EXPECT_FALSE(book.spread());
    EXPECT_TRUE(book.empty());
    EXPECT_TRUE(book.check_invariants());
}

TEST_F(OrderBookTest, NonCrossingOrdersRest) {
    auto r1 = submit(limit(1, Side::Buy, 100, 10));
    auto r2 = submit(limit(2, Side::Sell, 101, 5));

    EXPECT_TRUE(r1.accepted());
    EXPECT_EQ(r1.filled, 0u);
    EXPECT_EQ(r1.rested, 10u);
    EXPECT_EQ(r2.rested, 5u);
    EXPECT_TRUE(trades.empty());
    EXPECT_EQ(book.best_bid(), 100);
    EXPECT_EQ(book.best_ask(), 101);
    EXPECT_EQ(book.spread(), 1);
    EXPECT_EQ(book.order_count(), 2u);
    EXPECT_TRUE(book.check_invariants());
}

TEST_F(OrderBookTest, BestPricesTrackTheTopLevel) {
    submit(limit(1, Side::Buy, 99, 1));
    submit(limit(2, Side::Buy, 101, 1));
    submit(limit(3, Side::Buy, 100, 1));
    submit(limit(4, Side::Sell, 105, 1));
    submit(limit(5, Side::Sell, 103, 1));
    submit(limit(6, Side::Sell, 104, 1));

    EXPECT_EQ(book.best_bid(), 101);
    EXPECT_EQ(book.best_ask(), 103);
    EXPECT_EQ(book.level_count(Side::Buy), 3u);
    EXPECT_EQ(book.level_count(Side::Sell), 3u);
}

TEST_F(OrderBookTest, FullFillAtRestingPrice) {
    submit(limit(1, Side::Sell, 100, 10));
    auto r = submit(limit(2, Side::Buy, 102, 10));

    ASSERT_EQ(trades.size(), 1u);
    // Price improvement goes to the taker: the trade happens at the maker's price.
    EXPECT_EQ(trades[0], (Trade{2, 1, Side::Buy, 100, 10}));
    EXPECT_EQ(r.filled, 10u);
    EXPECT_EQ(r.rested, 0u);
    EXPECT_TRUE(book.empty());
    EXPECT_TRUE(book.check_invariants());
}

TEST_F(OrderBookTest, PartialFillOfRestingOrder) {
    submit(limit(1, Side::Sell, 100, 10));
    submit(limit(2, Side::Buy, 100, 4));

    ASSERT_EQ(trades.size(), 1u);
    EXPECT_EQ(trades[0].qty, 4u);
    ASSERT_NE(book.find(1), nullptr);
    EXPECT_EQ(book.find(1)->remaining, 6u);
    EXPECT_EQ(book.volume_at(Side::Sell, 100), 6u);
    EXPECT_FALSE(book.best_bid());
    EXPECT_TRUE(book.check_invariants());
}

TEST_F(OrderBookTest, PartialFillOfIncomingOrderRestsTheRemainder) {
    submit(limit(1, Side::Sell, 100, 3));
    auto r = submit(limit(2, Side::Buy, 100, 10));

    EXPECT_EQ(r.filled, 3u);
    EXPECT_EQ(r.rested, 7u);
    EXPECT_EQ(book.best_bid(), 100);
    EXPECT_FALSE(book.best_ask());
    EXPECT_EQ(book.volume_at(Side::Buy, 100), 7u);
    EXPECT_TRUE(book.check_invariants());
}

TEST_F(OrderBookTest, PricePriorityBestPriceFillsFirst) {
    submit(limit(1, Side::Sell, 102, 5));
    submit(limit(2, Side::Sell, 100, 5));
    submit(limit(3, Side::Sell, 101, 5));

    submit(limit(4, Side::Buy, 102, 12));

    ASSERT_EQ(trades.size(), 3u);
    EXPECT_EQ(trades[0], (Trade{4, 2, Side::Buy, 100, 5}));
    EXPECT_EQ(trades[1], (Trade{4, 3, Side::Buy, 101, 5}));
    EXPECT_EQ(trades[2], (Trade{4, 1, Side::Buy, 102, 2}));
    EXPECT_EQ(book.volume_at(Side::Sell, 102), 3u);
    EXPECT_TRUE(book.check_invariants());
}

TEST_F(OrderBookTest, TimePriorityWithinALevel) {
    submit(limit(1, Side::Buy, 100, 5));
    submit(limit(2, Side::Buy, 100, 5));
    submit(limit(3, Side::Buy, 100, 5));

    submit(limit(4, Side::Sell, 100, 7));

    ASSERT_EQ(trades.size(), 2u);
    EXPECT_EQ(trades[0].maker_id, 1u);
    EXPECT_EQ(trades[0].qty, 5u);
    EXPECT_EQ(trades[1].maker_id, 2u);
    EXPECT_EQ(trades[1].qty, 2u);
    EXPECT_EQ(book.find(2)->remaining, 3u);
    EXPECT_EQ(book.find(3)->remaining, 5u);
    EXPECT_TRUE(book.check_invariants());
}

TEST_F(OrderBookTest, LimitPriceStopsTheSweep) {
    submit(limit(1, Side::Sell, 100, 5));
    submit(limit(2, Side::Sell, 101, 5));
    submit(limit(3, Side::Sell, 102, 5));

    auto r = submit(limit(4, Side::Buy, 101, 20));

    EXPECT_EQ(trades.size(), 2u);
    EXPECT_EQ(r.filled, 10u);
    EXPECT_EQ(r.rested, 10u);
    EXPECT_EQ(book.best_bid(), 101);
    EXPECT_EQ(book.best_ask(), 102);
    EXPECT_TRUE(book.check_invariants());
}

TEST_F(OrderBookTest, SellSideSweepsBidsDownward) {
    submit(limit(1, Side::Buy, 100, 5));
    submit(limit(2, Side::Buy, 99, 5));
    submit(limit(3, Side::Buy, 98, 5));

    submit(limit(4, Side::Sell, 99, 8));

    ASSERT_EQ(trades.size(), 2u);
    EXPECT_EQ(trades[0], (Trade{4, 1, Side::Sell, 100, 5}));
    EXPECT_EQ(trades[1], (Trade{4, 2, Side::Sell, 99, 3}));
    EXPECT_EQ(book.best_bid(), 99);
    EXPECT_TRUE(book.check_invariants());
}

TEST_F(OrderBookTest, CancelHeadMiddleAndTail) {
    submit(limit(1, Side::Buy, 100, 1));
    submit(limit(2, Side::Buy, 100, 2));
    submit(limit(3, Side::Buy, 100, 3));
    submit(limit(4, Side::Buy, 100, 4));

    EXPECT_TRUE(book.cancel(2));  // middle
    EXPECT_TRUE(book.check_invariants());
    EXPECT_TRUE(book.cancel(1));  // head
    EXPECT_TRUE(book.check_invariants());
    EXPECT_TRUE(book.cancel(4));  // tail
    EXPECT_TRUE(book.check_invariants());

    EXPECT_EQ(book.volume_at(Side::Buy, 100), 3u);
    EXPECT_EQ(book.depth(Side::Buy, 10), (std::vector<LevelInfo>{{100, 3, 1}}));
}

TEST_F(OrderBookTest, CancellingLastOrderRemovesTheLevel) {
    submit(limit(1, Side::Sell, 100, 5));
    submit(limit(2, Side::Sell, 101, 5));
    EXPECT_TRUE(book.cancel(1));
    EXPECT_EQ(book.best_ask(), 101);
    EXPECT_EQ(book.level_count(Side::Sell), 1u);
    EXPECT_TRUE(book.check_invariants());
}

TEST_F(OrderBookTest, CancelUnknownOrFilledOrderFails) {
    EXPECT_FALSE(book.cancel(42));
    submit(limit(1, Side::Sell, 100, 5));
    submit(limit(2, Side::Buy, 100, 5));  // fills order 1
    EXPECT_FALSE(book.cancel(1));
    EXPECT_FALSE(book.cancel(2));  // fully filled taker never rested
}

TEST_F(OrderBookTest, CancelledOrderNoLongerTrades) {
    submit(limit(1, Side::Sell, 100, 5));
    submit(limit(2, Side::Sell, 100, 5));
    book.cancel(1);
    submit(limit(3, Side::Buy, 100, 5));
    ASSERT_EQ(trades.size(), 1u);
    EXPECT_EQ(trades[0].maker_id, 2u);
}

TEST_F(OrderBookTest, RejectsInvalidOrders) {
    EXPECT_EQ(submit(limit(1, Side::Buy, 100, 0)).reject, RejectReason::InvalidQuantity);
    EXPECT_EQ(submit(limit(1, Side::Buy, 0, 5)).reject, RejectReason::InvalidPrice);
    EXPECT_EQ(submit(limit(1, Side::Buy, -3, 5)).reject, RejectReason::InvalidPrice);
    EXPECT_TRUE(submit(limit(1, Side::Buy, 100, 5)).accepted());
    EXPECT_EQ(submit(limit(1, Side::Sell, 101, 5)).reject, RejectReason::DuplicateOrderId);
    EXPECT_EQ(book.order_count(), 1u);
    EXPECT_TRUE(book.check_invariants());
}

TEST_F(OrderBookTest, ModifyDownKeepsTimePriority) {
    submit(limit(1, Side::Buy, 100, 10));
    submit(limit(2, Side::Buy, 100, 10));

    auto r = book.modify(1, 100, 4, trades);
    EXPECT_TRUE(r.accepted());
    EXPECT_EQ(book.volume_at(Side::Buy, 100), 14u);

    submit(limit(3, Side::Sell, 100, 4));
    ASSERT_EQ(trades.size(), 1u);
    EXPECT_EQ(trades[0].maker_id, 1u);  // still first in the queue
    EXPECT_TRUE(book.check_invariants());
}

TEST_F(OrderBookTest, ModifyUpLosesTimePriority) {
    submit(limit(1, Side::Buy, 100, 5));
    submit(limit(2, Side::Buy, 100, 5));

    book.modify(1, 100, 8, trades);
    submit(limit(3, Side::Sell, 100, 5));

    ASSERT_EQ(trades.size(), 1u);
    EXPECT_EQ(trades[0].maker_id, 2u);
    EXPECT_EQ(book.find(1)->remaining, 8u);
    EXPECT_TRUE(book.check_invariants());
}

TEST_F(OrderBookTest, ModifyPriceMovesTheOrder) {
    submit(limit(1, Side::Buy, 100, 5));
    book.modify(1, 98, 5, trades);
    EXPECT_EQ(book.best_bid(), 98);
    EXPECT_EQ(book.volume_at(Side::Buy, 100), 0u);
    EXPECT_EQ(book.level_count(Side::Buy), 1u);
    EXPECT_TRUE(book.check_invariants());
}

TEST_F(OrderBookTest, ModifyIntoTheSpreadCanTrade) {
    submit(limit(1, Side::Sell, 101, 3));
    submit(limit(2, Side::Buy, 99, 5));

    auto r = book.modify(2, 101, 5, trades);
    ASSERT_EQ(trades.size(), 1u);
    EXPECT_EQ(trades[0], (Trade{2, 1, Side::Buy, 101, 3}));
    EXPECT_EQ(r.filled, 3u);
    EXPECT_EQ(r.rested, 2u);
    EXPECT_EQ(book.best_bid(), 101);
    EXPECT_TRUE(book.check_invariants());
}

TEST_F(OrderBookTest, ModifyToZeroCancels) {
    submit(limit(1, Side::Buy, 100, 5));
    EXPECT_TRUE(book.modify(1, 100, 0, trades).accepted());
    EXPECT_TRUE(book.empty());
    EXPECT_EQ(book.modify(1, 100, 5, trades).reject, RejectReason::UnknownOrder);
}

TEST_F(OrderBookTest, DepthAggregatesLevelsInPriorityOrder) {
    submit(limit(1, Side::Sell, 101, 5));
    submit(limit(2, Side::Sell, 101, 7));
    submit(limit(3, Side::Sell, 103, 2));
    submit(limit(4, Side::Sell, 102, 1));

    auto d = book.depth(Side::Sell, 2);
    EXPECT_EQ(d, (std::vector<LevelInfo>{{101, 12, 2}, {102, 1, 1}}));
}

TEST_F(OrderBookTest, PoolReusesSlotsAcrossManyOrders) {
    for (OrderId i = 1; i <= 100'000; ++i) {
        submit(limit(i, Side::Buy, 100, 1));
        book.cancel(i);
    }
    EXPECT_TRUE(book.empty());
    EXPECT_TRUE(book.check_invariants());
}

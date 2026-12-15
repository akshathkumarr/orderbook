#include <gtest/gtest.h>

#include "lob/matching_engine.hpp"

using namespace lob;

namespace {

OrderRequest limit(OrderId id, Side side, Price price, Quantity qty) {
    return {id, side, OrderType::Limit, TimeInForce::GTC, price, qty};
}

}  // namespace

TEST(MatchingEngine, SymbolsAreRegisteredAndLookedUp) {
    MatchingEngine eng;
    auto aapl = eng.add_symbol("AAPL");
    auto msft = eng.add_symbol("MSFT");
    EXPECT_NE(aapl, msft);
    EXPECT_EQ(eng.symbol("AAPL"), aapl);
    EXPECT_EQ(eng.symbol_name(msft), "MSFT");
    EXPECT_FALSE(eng.symbol("TSLA"));
    EXPECT_THROW(eng.add_symbol("AAPL"), std::invalid_argument);
}

TEST(MatchingEngine, BooksAreIsolated) {
    MatchingEngine     eng;
    auto               a = eng.add_symbol("A");
    auto               b = eng.add_symbol("B");
    std::vector<Trade> trades;

    eng.submit(a, limit(1, Side::Sell, 100, 5), trades);
    eng.submit(b, limit(2, Side::Buy, 100, 5), trades);  // same price, other book

    EXPECT_TRUE(trades.empty());
    EXPECT_EQ(eng.book(a).best_ask(), 100);
    EXPECT_EQ(eng.book(b).best_bid(), 100);
}

TEST(MatchingEngine, OrderIdsAreUniqueAcrossSymbols) {
    MatchingEngine     eng;
    auto               a = eng.add_symbol("A");
    auto               b = eng.add_symbol("B");
    std::vector<Trade> trades;

    EXPECT_TRUE(eng.submit(a, limit(7, Side::Buy, 100, 5), trades).accepted());
    EXPECT_EQ(eng.submit(b, limit(7, Side::Buy, 100, 5), trades).reject,
              RejectReason::DuplicateOrderId);
}

TEST(MatchingEngine, CancelAndModifyRouteById) {
    MatchingEngine     eng;
    eng.add_symbol("A");
    auto               b = eng.add_symbol("B");
    std::vector<Trade> trades;

    eng.submit(b, limit(1, Side::Buy, 100, 5), trades);
    EXPECT_TRUE(eng.modify(1, 101, 5, trades).accepted());
    EXPECT_EQ(eng.book(b).best_bid(), 101);
    EXPECT_TRUE(eng.cancel(1));
    EXPECT_FALSE(eng.cancel(1));
    EXPECT_TRUE(eng.book(b).empty());
}

TEST(MatchingEngine, FilledOrdersAreForgotten) {
    MatchingEngine     eng;
    auto               a = eng.add_symbol("A");
    std::vector<Trade> trades;

    eng.submit(a, limit(1, Side::Sell, 100, 5), trades);
    eng.submit(a, limit(2, Side::Buy, 100, 5), trades);

    EXPECT_FALSE(eng.cancel(1));
    EXPECT_EQ(eng.modify(1, 100, 1, trades).reject, RejectReason::UnknownOrder);
    // The id is free again once the order is gone.
    EXPECT_TRUE(eng.submit(a, limit(1, Side::Buy, 99, 1), trades).accepted());
}

TEST(MatchingEngine, TracksTradeStatistics) {
    MatchingEngine     eng;
    auto               a = eng.add_symbol("A");
    std::vector<Trade> trades;

    eng.submit(a, limit(1, Side::Sell, 100, 5), trades);
    eng.submit(a, limit(2, Side::Sell, 101, 5), trades);
    eng.submit(a, limit(3, Side::Buy, 101, 7), trades);

    EXPECT_EQ(eng.trade_count(), 2u);
    EXPECT_EQ(eng.traded_volume(), 7u);
}

TEST(MatchingEngine, ModifyThatFullyFillsRemovesRouting) {
    MatchingEngine     eng;
    auto               a = eng.add_symbol("A");
    std::vector<Trade> trades;

    eng.submit(a, limit(1, Side::Sell, 101, 5), trades);
    eng.submit(a, limit(2, Side::Buy, 99, 5), trades);
    eng.modify(2, 101, 5, trades);  // crosses and fills completely

    EXPECT_EQ(trades.size(), 1u);
    EXPECT_FALSE(eng.cancel(2));
    EXPECT_FALSE(eng.cancel(1));
    EXPECT_TRUE(eng.book(a).empty());
}

// Walks through a few order book scenarios and prints the book after each.
#include <cstdio>

#include "lob/matching_engine.hpp"

using namespace lob;

namespace {

void print_book(const OrderBook& book) {
    auto asks = book.depth(Side::Sell, 5);
    auto bids = book.depth(Side::Buy, 5);
    std::printf("    %8s %8s | %-8s %-8s\n", "bid qty", "bid", "ask", "ask qty");
    for (std::size_t i = 0; i < std::max(asks.size(), bids.size()); ++i) {
        if (i < bids.size()) std::printf("    %8llu %8lld | ", (unsigned long long)bids[i].qty, (long long)bids[i].price);
        else                 std::printf("    %8s %8s | ", "", "");
        if (i < asks.size()) std::printf("%-8lld %-8llu\n", (long long)asks[i].price, (unsigned long long)asks[i].qty);
        else                 std::printf("\n");
    }
    std::printf("\n");
}

void print_trades(const std::vector<Trade>& trades) {
    for (const auto& t : trades) {
        std::printf("    TRADE  taker #%llu %s  maker #%llu  %llu @ %lld\n",
                    (unsigned long long)t.taker_id, t.taker_side == Side::Buy ? "BUY " : "SELL",
                    (unsigned long long)t.maker_id, (unsigned long long)t.qty, (long long)t.price);
    }
    if (!trades.empty()) std::printf("\n");
}

}  // namespace

int main() {
    MatchingEngine     engine;
    const SymbolId     sym = engine.add_symbol("ACME");
    std::vector<Trade> trades;

    auto step = [&](const char* title, auto&& action) {
        trades.clear();
        std::printf("== %s\n", title);
        action();
        print_trades(trades);
        print_book(engine.book(sym));
    };

    step("Seed the book with resting quotes", [&] {
        engine.submit(sym, {1, Side::Buy, OrderType::Limit, TimeInForce::GTC, 9'990, 100}, trades);
        engine.submit(sym, {2, Side::Buy, OrderType::Limit, TimeInForce::GTC, 9'980, 200}, trades);
        engine.submit(sym, {3, Side::Buy, OrderType::Limit, TimeInForce::GTC, 9'990, 50}, trades);
        engine.submit(sym, {4, Side::Sell, OrderType::Limit, TimeInForce::GTC, 10'010, 80}, trades);
        engine.submit(sym, {5, Side::Sell, OrderType::Limit, TimeInForce::GTC, 10'020, 150}, trades);
    });

    step("Aggressive buy 120 @ 10020 sweeps two ask levels", [&] {
        engine.submit(sym, {6, Side::Buy, OrderType::Limit, TimeInForce::GTC, 10'020, 120}, trades);
    });

    step("Market sell 120: fills #1 then #3 at 9990 (time priority)", [&] {
        engine.submit(sym, {7, Side::Sell, OrderType::Market, TimeInForce::IOC, 0, 120}, trades);
    });

    step("FOK buy 500 @ 10020 is rejected: not enough liquidity", [&] {
        auto r = engine.submit(sym, {8, Side::Buy, OrderType::Limit, TimeInForce::FOK, 10'020, 500}, trades);
        std::printf("    result: %s\n", r.reject == RejectReason::FokNotFillable ? "rejected (FOK not fillable)" : "accepted");
    });

    step("Modify #2 up to 9995, cancel #5", [&] {
        engine.modify(2, 9'995, 200, trades);
        engine.cancel(5);
    });

    std::printf("Total trades: %llu, volume: %llu\n", (unsigned long long)engine.trade_count(),
                (unsigned long long)engine.traded_volume());
}

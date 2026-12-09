#include "fulcrum/matching_engine.hpp"
#include "fulcrum/order_book.hpp"

#include <iomanip>
#include <iostream>

namespace {

void print_book(const fulcrum::OrderBook& book) {
    auto asks = book.ask_levels(5);
    auto bids = book.bid_levels(5);

    std::cout << "\n=== " << book.symbol() << " ===\n";
    std::cout << "ASKS\n";
    for (auto it = asks.rbegin(); it != asks.rend(); ++it) {
        std::cout << "  " << std::setw(8) << it->first << "   " << it->second << "\n";
    }
    std::cout << "  --------------------\n";
    std::cout << "BIDS\n";
    for (const auto& level : bids) {
        std::cout << "  " << std::setw(8) << level.first << "   " << level.second << "\n";
    }

    std::cout << "\n";
    if (auto spread = book.spread()) {
        std::cout << "Spread: " << *spread << " ticks";
    } else {
        std::cout << "Spread: n/a";
    }
    if (auto mid = book.mid_price()) {
        std::cout << "  |  Mid: " << *mid;
    }
    std::cout << "\n";
}

void print_trades(const std::vector<fulcrum::Trade>& trades) {
    if (trades.empty()) {
        std::cout << "  (no trades)\n";
        return;
    }
    for (const auto& t : trades) {
        std::cout << "  TRADE  buy=" << t.buy_order_id << " (acct " << t.buy_account << ")"
                  << "  sell=" << t.sell_order_id << " (acct " << t.sell_account << ")"
                  << "  price=" << t.price << "  qty=" << t.quantity << "\n";
    }
}

void run_order_book_demo() {
    using namespace fulcrum;

    OrderBook book("FULCRUM-DEMO");

    book.add_order(1, /*account=*/101, Side::Buy, 10098, 200);
    book.add_order(2, /*account=*/102, Side::Buy, 10095, 400);
    book.add_order(3, /*account=*/103, Side::Sell, 10102, 150);
    book.add_order(4, /*account=*/104, Side::Sell, 10105, 300);
    book.add_order(5, /*account=*/105, Side::Buy, 10098, 100); // joins order 1's level, behind it

    print_book(book);

    std::cout << "\nCancelling order 3 (best ask)...\n";
    book.cancel_order(3);
    print_book(book);

    std::cout << "\nOrder 1 fills 120 of its 200 (partial fill)...\n";
    book.reduce_quantity(1, 120);
    print_book(book);
}

void run_matching_engine_demo() {
    using namespace fulcrum;

    std::cout << "\n\n=== Matching engine ===\n";
    MatchingEngine engine("FULCRUM-MATCH");

    std::cout << "\nResting: SELL 100 @ 10010 (order 10), SELL 200 @ 10015 (order 11)\n";
    engine.submit({10, /*account=*/10, Side::Sell, OrderType::Limit, 10010, 100, TimeInForce::GTC});
    engine.submit({11, /*account=*/11, Side::Sell, OrderType::Limit, 10015, 200, TimeInForce::GTC});
    print_book(engine.book());

    std::cout << "\nIncoming: BUY 350 @ 10015 limit, GTC (order 12) -- wants more than the "
                 "300 available, so it walks both levels and rests the leftover 50\n";
    auto r1 = engine.submit({12, /*account=*/12, Side::Buy, OrderType::Limit, 10015, 350, TimeInForce::GTC});
    print_trades(r1.trades);
    std::cout << "  resting remainder: " << r1.resting_quantity << "\n";
    print_book(engine.book());

    std::cout << "\nNew resting order: SELL 80 @ 10025 (order 13) -- above order 12's bid, so it just rests\n";
    engine.submit({13, /*account=*/13, Side::Sell, OrderType::Limit, 10025, 80, TimeInForce::GTC});
    print_book(engine.book());

    std::cout << "\nIncoming: BUY 1000 @ market, FOK (order 14) -- only 80 available, should reject cleanly\n";
    auto r2 = engine.submit({14, /*account=*/14, Side::Buy, OrderType::Market, 0, 1000, TimeInForce::FOK});
    std::cout << "  rejected: " << std::boolalpha << r2.rejected << "\n";
    print_trades(r2.trades);
    print_book(engine.book());

    std::cout << "\nReplacing order 12 (resting BUY 50 @ 10015) to BUY 50 @ 10025 -- "
                 "now crosses order 13, so the replace itself executes a trade\n";
    auto r3 = engine.replace_order(12, 10025, 50);
    print_trades(r3.trades);
    print_book(engine.book());
}

} // namespace

int main() {
    run_order_book_demo();
    run_matching_engine_demo();
    return 0;
}

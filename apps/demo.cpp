#include "fulcrum/matching_engine.hpp"
#include "fulcrum/order_book.hpp"
#include "fulcrum/venue.hpp"

#include <iomanip>
#include <iostream>
#include <map>
#include <string>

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

// --- Venue: risk, matching and positions together ---

const std::map<fulcrum::AccountId, std::string> kNames = {{1, "MM"}, {2, "FUND"}, {3, "HFT"}};

std::string name_of(fulcrum::AccountId account) {
    auto it = kNames.find(account);
    return it != kNames.end() ? it->second : "acct " + std::to_string(account);
}

void report(const fulcrum::Venue::Result& r) {
    using fulcrum::Venue;
    std::cout << "  -> " << fulcrum::to_string(r.status);
    if (r.reject_reason) std::cout << " (" << fulcrum::to_string(*r.reject_reason) << ")";
    if (r.status == Venue::Status::Accepted && r.resting_quantity > 0) {
        std::cout << ", resting " << r.resting_quantity;
    }
    std::cout << "\n";
    for (const auto& t : r.trades) {
        std::cout << "     TRADE  " << name_of(t.buy_account) << " buys " << t.quantity << " from "
                  << name_of(t.sell_account) << " @ " << t.price << "\n";
    }
    for (const auto& c : r.self_trade_cancelled) {
        std::cout << "     SELF-TRADE PREVENTED  resting order " << c.order_id << " (" << c.quantity
                  << ") cancelled instead of trading with its own account\n";
    }
    for (auto account : r.killed_accounts) {
        std::cout << "     KILL SWITCH  " << name_of(account) << " hit its loss limit\n";
    }
    for (auto id : r.kill_cancelled) {
        std::cout << "     KILL CANCEL  resting order " << id << " pulled\n";
    }
}

void print_positions(const fulcrum::Venue& venue) {
    using namespace fulcrum;
    const Price mark = venue.reference_price();
    std::cout << "\nPositions marked at " << mark << ":\n";
    std::cout << "  " << std::left << std::setw(6) << "acct" << std::right << std::setw(10) << "position"
              << std::setw(12) << "avg cost" << std::setw(12) << "realized" << std::setw(13) << "unrealized"
              << std::setw(10) << "total" << "\n";
    std::int64_t net_position = 0;
    std::int64_t net_pnl = 0;
    for (AccountId account : venue.positions().accounts()) {
        const auto& pk = venue.positions();
        std::cout << "  " << std::left << std::setw(6) << name_of(account) << std::right << std::setw(10)
                  << pk.position(account) << std::setw(12);
        if (auto avg = pk.average_cost(account)) {
            std::cout << std::fixed << std::setprecision(1) << *avg;
        } else {
            std::cout << "-";
        }
        std::cout << std::setw(12) << pk.realized_pnl(account) << std::setw(13) << pk.unrealized_pnl(account, mark)
                  << std::setw(10) << pk.total_pnl(account, mark)
                  << (venue.kill_switch_engaged(account) ? "   [killed]" : "") << "\n";
        net_position += pk.position(account);
        net_pnl += pk.total_pnl(account, mark);
    }
    std::cout << "  net position " << net_position << ", net P&L " << net_pnl
              << " (zero-sum: every tick one account makes, another loses)\n";
}

void run_venue_demo() {
    using namespace fulcrum;

    std::cout << "\n\n=== Venue: pre-trade risk + matching + positions ===\n";

    VenueConfig config;
    config.reference_seed = 10000; // price band is measured from here until the first trade
    config.max_abs_price = 1'000'000;
    Venue venue("FULCRUM-VENUE", config);

    RiskLimits limits;
    limits.max_order_quantity = 500;
    limits.max_order_notional = 10'000'000;
    limits.max_long = 300;
    limits.max_short = 300;
    limits.price_band_ticks = 200;
    limits.max_orders_per_window = 100;
    limits.rate_window = 1'000'000; // 1 ms of simulated time
    limits.max_loss = 20'000;

    RiskLimits fund = limits;
    fund.max_loss = 5'000;
    RiskLimits hft = limits;
    hft.max_orders_per_window = 3;

    venue.register_account(1, limits); // MM
    venue.register_account(2, fund);   // FUND
    venue.register_account(3, hft);    // HFT

    std::cout << "\nLimits: |position| <= 300, band +/-200 ticks, FUND max loss 5000, "
                 "HFT max 3 orders per simulated ms\n";

    Timestamp now = 0;
    auto step = [&](Timestamp dt = 1'000) { return now += dt; };
    auto limit = [](OrderId id, AccountId account, Side side, Price price, Quantity qty) {
        return Venue::NewOrder{id, account, side, OrderType::Limit, price, qty, TimeInForce::GTC};
    };

    std::cout << "\n1. MM quotes BUY 100 @ 9990 / SELL 100 @ 10010\n";
    report(venue.submit(limit(1, 1, Side::Buy, 9990, 100), step()));
    report(venue.submit(limit(2, 1, Side::Sell, 10010, 100), step()));

    std::cout << "\n2. FUND buys 60 @ 10010\n";
    report(venue.submit(limit(3, 2, Side::Buy, 10010, 60), step()));

    std::cout << "\n3. FUND tries to buy 300 more: 60 held + 300 would exceed the 300 long limit\n";
    report(venue.submit(limit(4, 2, Side::Buy, 10010, 300), step()));

    std::cout << "\n4. HFT fires 4 bids within the same millisecond\n";
    for (OrderId id = 5; id <= 8; ++id) {
        report(venue.submit(limit(id, 3, Side::Buy, 9950 + static_cast<Price>(id), 10), step(100)));
    }
    std::cout << "   HFT pulls its 3 bids: cancels skip the rate limit\n";
    for (OrderId id = 5; id <= 7; ++id) report(venue.cancel(id, 3, step(100)));

    std::cout << "\n5. MM sends SELL 50 @ 9990, which would cross its own bid\n";
    report(venue.submit(limit(9, 1, Side::Sell, 9990, 50), step()));

    std::cout << "\n6. FUND rests a bid; 1 ms later HFT bids 9900 and MM sells into it\n";
    report(venue.submit(limit(10, 2, Side::Buy, 9850, 20), step()));
    step(1'000'000);
    report(venue.submit(limit(11, 3, Side::Buy, 9900, 10), step()));
    std::cout << "   The trade moves the mark to 9900: FUND, long 60 from 10010, is now down 6600\n";
    report(venue.submit(limit(12, 1, Side::Sell, 9900, 10), step()));

    std::cout << "\n7. FUND tries to sell out: its kill switch stays on until an operator clears it\n";
    report(venue.submit(limit(13, 2, Side::Sell, 9900, 60), step()));

    print_book(venue.book());
    print_positions(venue);
}

} // namespace

int main() {
    run_order_book_demo();
    run_matching_engine_demo();
    run_venue_demo();
    return 0;
}

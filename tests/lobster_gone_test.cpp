// Which orders the replay forgets after a venue result, and which of them
// left before the feed said so. Self-trade prevention and the loss kill
// switch can't happen inside a replay (two accounts that never trade with
// themselves, no loss limit), so they are driven through a venue here.
#include "lobster_gone.hpp"

#include <gtest/gtest.h>

using namespace fulcrum;
using fulcrum::lobster::detail::Gone;
using fulcrum::lobster::detail::orders_gone;

namespace {

constexpr AccountId A = 1;
constexpr AccountId B = 2;
constexpr AccountId C = 3;

RiskLimits limits(std::int64_t max_loss) {
    RiskLimits l;
    l.max_order_quantity = 1000;
    l.max_order_notional = 1'000'000'000'000;
    l.max_long = 500;
    l.max_short = 500;
    l.price_band_ticks = 100;
    l.max_orders_per_window = 1'000'000;
    l.rate_window = 1000;
    l.max_loss = max_loss;
    return l;
}

Venue venue(std::int64_t b_max_loss = 1'000'000'000) {
    VenueConfig config;
    config.reference_seed = 100;
    config.max_abs_price = 1'000'000;
    Venue v("TEST", config);
    v.register_account(A, limits(1'000'000'000));
    v.register_account(B, limits(b_max_loss));
    v.register_account(C, limits(1'000'000'000));
    return v;
}

Venue::NewOrder order(OrderId id, AccountId account, Side side, Price price, Quantity qty) {
    return {id, account, side, OrderType::Limit, price, qty, TimeInForce::GTC};
}

const auto none = [](OrderId) { return false; };

} // namespace

TEST(LobsterGone, SelfTradeCancelLeftEarlyWithItsSize) {
    Venue v = venue();
    ASSERT_EQ(v.submit(order(1, A, Side::Sell, 100, 10), 1).status, Venue::Status::Accepted);
    const Venue::Result r = v.submit(order(2, A, Side::Buy, 100, 4), 2);
    ASSERT_EQ(r.self_trade_cancelled.size(), 1u);
    const std::vector<Gone> gone = orders_gone(r, std::nullopt, none);
    ASSERT_EQ(gone.size(), 1u);
    EXPECT_EQ(gone[0].id, 1u);
    EXPECT_TRUE(gone[0].early);
    EXPECT_EQ(gone[0].quantity, std::optional<Quantity>(10));
}

TEST(LobsterGone, KillSwitchCancelLeftEarly) {
    // B buys 10 at 100 and rests a bid at 90. A trade at 94 between A and
    // C marks B down 60, past its loss limit of 50: B's bid is cancelled.
    Venue v = venue(50);
    ASSERT_EQ(v.submit(order(1, A, Side::Sell, 100, 10), 1).status, Venue::Status::Accepted);
    ASSERT_EQ(v.submit(order(2, B, Side::Buy, 100, 10), 2).trades.size(), 1u);
    ASSERT_EQ(v.submit(order(3, B, Side::Buy, 90, 5), 3).status, Venue::Status::Accepted);
    ASSERT_EQ(v.submit(order(4, A, Side::Sell, 94, 1), 4).status, Venue::Status::Accepted);
    const Venue::Result r = v.submit(order(5, C, Side::Buy, 94, 1), 5);
    ASSERT_EQ(r.kill_cancelled, std::vector<OrderId>{3});
    const std::vector<Gone> gone = orders_gone(r, OrderId{4}, none);
    ASSERT_EQ(gone.size(), 2u);
    EXPECT_EQ(gone[0].id, 3u); // cancels come first
    EXPECT_TRUE(gone[0].early);
    EXPECT_FALSE(gone[0].quantity.has_value());
    EXPECT_EQ(gone[1].id, 4u); // the fill the feed named
    EXPECT_FALSE(gone[1].early);
}

TEST(LobsterGone, FillsAreEarlyUnlessExpectedOrNamed) {
    // One aggressor takes orders 1, 2 and 3 in turn.
    Venue v = venue();
    ASSERT_EQ(v.submit(order(1, A, Side::Sell, 100, 3), 1).status, Venue::Status::Accepted);
    ASSERT_EQ(v.submit(order(2, A, Side::Sell, 100, 4), 2).status, Venue::Status::Accepted);
    ASSERT_EQ(v.submit(order(3, A, Side::Sell, 100, 5), 3).status, Venue::Status::Accepted);
    const Venue::Result r = v.submit(order(9, B, Side::Buy, 100, 12), 4);
    ASSERT_EQ(r.trades.size(), 3u);
    const std::vector<Gone> gone = orders_gone(r, OrderId{2}, [](OrderId id) { return id == 3; });
    ASSERT_EQ(gone.size(), 3u);
    EXPECT_EQ(gone[0].id, 1u);
    EXPECT_TRUE(gone[0].early); // filled in place of the named order
    EXPECT_EQ(gone[0].quantity, std::optional<Quantity>(3));
    EXPECT_FALSE(gone[1].early); // the order the message named
    EXPECT_FALSE(gone[2].early); // named by an earlier message of the sweep
    EXPECT_EQ(gone[2].quantity, std::optional<Quantity>(5));
}

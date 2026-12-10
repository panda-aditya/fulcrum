#include "fulcrum/checked_math.hpp"
#include "fulcrum/venue.hpp"

#include <gtest/gtest.h>

using namespace fulcrum;

namespace {

constexpr AccountId A = 1;
constexpr AccountId B = 2;

VenueConfig default_config() {
    VenueConfig c;
    c.reference_seed = 10000;
    c.max_abs_price = 1'000'000;
    return c;
}

RiskLimits default_limits() {
    RiskLimits l;
    l.max_order_quantity = 1000;
    l.max_order_notional = 1'000'000'000'000;
    l.max_long = 500;
    l.max_short = 500;
    l.price_band_ticks = 100;
    l.max_orders_per_window = 1'000'000;
    l.rate_window = 1000;
    l.max_loss = 1'000'000'000;
    return l;
}

Venue venue_with(const RiskLimits& limits = default_limits(), VenueConfig config = default_config()) {
    Venue venue("TEST", config);
    venue.register_account(A, limits);
    venue.register_account(B, limits);
    return venue;
}

Venue::NewOrder buy(OrderId id, AccountId account, Price price, Quantity qty,
                    TimeInForce tif = TimeInForce::GTC) {
    return {id, account, Side::Buy, OrderType::Limit, price, qty, tif};
}

Venue::NewOrder sell(OrderId id, AccountId account, Price price, Quantity qty,
                     TimeInForce tif = TimeInForce::GTC) {
    return {id, account, Side::Sell, OrderType::Limit, price, qty, tif};
}

Venue::NewOrder market(OrderId id, AccountId account, Side side, Quantity qty) {
    return {id, account, side, OrderType::Market, 0, qty, TimeInForce::IOC};
}

} // namespace

// --- construction and registration ---

TEST(VenueTest, InvalidConfig_Throws) {
    VenueConfig c = default_config();
    c.max_abs_price = 0;
    EXPECT_THROW(Venue("X", c), std::invalid_argument);
    c = default_config();
    c.max_abs_price = checked::kMax / 4 + 1;
    EXPECT_THROW(Venue("X", c), std::invalid_argument);
    c = default_config();
    c.reference_seed = c.max_abs_price + 1;
    EXPECT_THROW(Venue("X", c), std::invalid_argument);
}

TEST(VenueTest, Register_PositionLimitsTooLargeForPriceRange_Throws) {
    Venue venue("TEST", default_config()); // max_abs_price 1e6
    auto limits = default_limits();
    limits.max_long = (checked::kMax / 4) / 1'000'000 + 1;
    EXPECT_THROW(venue.register_account(A, limits), std::invalid_argument);
    limits = default_limits();
    limits.max_short = (std::int64_t{1} << 31) + 1; // too big for exact partial closes regardless of price
    EXPECT_THROW(venue.register_account(A, limits), std::invalid_argument);
    EXPECT_FALSE(venue.risk().is_registered(A));
}

// --- accepted flow ---

TEST(VenueTest, Trade_UpdatesPositionsBothSides_AndLastTradePrice) {
    auto venue = venue_with();
    auto rest = venue.submit(sell(1, B, 10010, 30), 0);
    EXPECT_EQ(rest.status, Venue::Status::Accepted);
    EXPECT_EQ(rest.resting_quantity, 30u);

    auto take = venue.submit(buy(2, A, 10010, 50), 1);
    EXPECT_EQ(take.status, Venue::Status::Accepted);
    ASSERT_EQ(take.trades.size(), 1u);
    EXPECT_EQ(take.resting_quantity, 20u);

    EXPECT_EQ(venue.positions().position(A), 30);
    EXPECT_EQ(venue.positions().position(B), -30);
    EXPECT_EQ(venue.positions().cost_basis(A), 30 * 10010);
    EXPECT_EQ(venue.last_trade_price(), Price{10010});
}

TEST(VenueTest, ReferencePrice_SeedThenMidThenLastTrade) {
    auto venue = venue_with();
    EXPECT_EQ(venue.reference_price(), 10000); // seed

    venue.submit(buy(1, A, 9990, 10), 0);
    EXPECT_EQ(venue.reference_price(), 10000); // one-sided book: still the seed
    venue.submit(sell(2, B, 10005, 10), 1);
    EXPECT_EQ(venue.reference_price(), 9997);  // integer mid: 9990 + 15 / 2

    venue.submit(sell(3, B, 9990, 5), 2);      // trades at 9990
    EXPECT_EQ(venue.reference_price(), 9990);  // last trade wins over the mid
}

TEST(VenueTest, FokThatCannotFill_ReportsFokUnfilled_NothingChanges) {
    auto venue = venue_with();
    venue.submit(sell(1, B, 10000, 10), 0);
    auto result = venue.submit(buy(2, A, 10000, 20, TimeInForce::FOK), 1);
    EXPECT_EQ(result.status, Venue::Status::FokUnfilled);
    EXPECT_EQ(venue.book().depth_at(Side::Sell, 10000), 10u);
    EXPECT_EQ(venue.positions().position(A), 0);
}

// --- rejections leave everything untouched ---

TEST(VenueTest, RiskReject_LeavesBookAndPositionsUnchanged_ButCountsTowardRate) {
    auto limits = default_limits();
    limits.max_orders_per_window = 2;
    auto venue = venue_with(limits);

    auto too_big = venue.submit(buy(1, A, 10000, 5000), 0);
    EXPECT_EQ(too_big.status, Venue::Status::Rejected);
    EXPECT_EQ(too_big.reject_reason, RejectReason::OrderQuantity);
    EXPECT_FALSE(venue.book().contains(1));
    EXPECT_EQ(venue.positions().position(A), 0);

    EXPECT_EQ(venue.submit(buy(2, A, 10000, 10), 1).status, Venue::Status::Accepted);
    auto throttled = venue.submit(buy(3, A, 10000, 10), 2);
    EXPECT_EQ(throttled.reject_reason, RejectReason::RateLimited); // the rejected order used up a slot
}

TEST(VenueTest, PriceOutOfRange_RejectedBeforeRisk) {
    auto limits = default_limits();
    limits.max_orders_per_window = 1;
    auto venue = venue_with(limits);

    auto result = venue.submit(buy(1, A, 1'000'001, 10), 0);
    EXPECT_EQ(result.status, Venue::Status::Rejected);
    EXPECT_EQ(result.reject_reason, RejectReason::PriceOutOfRange);
    // Risk never saw it, so the one-message rate budget is still free.
    EXPECT_EQ(venue.submit(buy(2, A, 10000, 10), 1).status, Venue::Status::Accepted);
}

TEST(VenueTest, UnregisteredAccount_Rejected) {
    auto venue = venue_with();
    auto result = venue.submit(buy(1, 99, 10000, 10), 0);
    EXPECT_EQ(result.reject_reason, RejectReason::UnknownAccount);
}

TEST(VenueTest, MalformedInput_Throws) {
    auto venue = venue_with();
    EXPECT_THROW(venue.submit(buy(1, A, 10000, 0), 0), std::invalid_argument);
    venue.submit(buy(1, A, 10000, 10), 5);
    EXPECT_THROW(venue.submit(buy(1, A, 10000, 10), 6), std::invalid_argument); // id still resting
    EXPECT_THROW(venue.cancel(1, A, 4), std::invalid_argument);                 // time went backwards
    EXPECT_THROW(venue.replace(1, A, 10000, 0, 7), std::invalid_argument);
}

// --- exposure follows the book ---

TEST(VenueTest, PassiveFill_MovesExposureFromOpenToPosition) {
    auto limits = default_limits();
    limits.max_long = 100;
    auto venue = venue_with(limits);

    EXPECT_EQ(venue.submit(buy(1, A, 10000, 100), 0).status, Venue::Status::Accepted);
    EXPECT_EQ(venue.submit(buy(2, A, 10000, 1), 1).reject_reason, RejectReason::PositionLimit);

    venue.submit(sell(3, B, 10000, 40), 2); // fills 40 of A's resting buy
    EXPECT_EQ(venue.positions().position(A), 40);
    EXPECT_EQ(venue.book().open_quantity(A, Side::Buy), 60u);
    // Still 40 + 60 = 100 worst case: no room for more.
    EXPECT_EQ(venue.submit(buy(4, A, 10000, 1), 3).reject_reason, RejectReason::PositionLimit);

    venue.cancel(1, A, 4); // pull the rest: worst case drops to 40
    EXPECT_EQ(venue.submit(buy(5, A, 10000, 60), 5).status, Venue::Status::Accepted);
    EXPECT_EQ(venue.submit(buy(6, A, 10000, 1), 6).reject_reason, RejectReason::PositionLimit);
}

TEST(VenueTest, SelfTradeCancel_ReleasesExposure) {
    auto limits = default_limits();
    limits.max_long = 100;
    auto venue = venue_with(limits); // CancelResting by default

    venue.submit(buy(1, A, 10000, 100), 0);
    auto result = venue.submit(sell(2, A, 10000, 10), 1); // crosses A's own buy
    ASSERT_EQ(result.self_trade_cancelled.size(), 1u);
    EXPECT_TRUE(result.trades.empty());
    EXPECT_EQ(venue.book().open_quantity(A, Side::Buy), 0u);

    // The cancelled 100 no longer counts, so A can bid 100 again.
    EXPECT_EQ(venue.submit(buy(3, A, 9990, 100), 2).status, Venue::Status::Accepted);
}

// --- market orders ---

TEST(VenueTest, MarketOrder_ProtectedAtBandEdge_DoesNotHitStaleQuote) {
    auto venue = venue_with(); // band 100
    venue.submit(sell(1, B, 10090, 10), 0); // within the band of the 10000 seed
    venue.submit(buy(2, A, 9950, 5), 1);
    venue.submit(sell(3, B, 9950, 5), 2);   // trade at 9950: reference moves down
    ASSERT_EQ(venue.reference_price(), 9950);

    // Protection price is 9950 + 100 = 10050, so the 10090 ask is out of reach.
    auto result = venue.submit(market(4, A, Side::Buy, 10), 3);
    EXPECT_EQ(result.status, Venue::Status::Accepted);
    EXPECT_TRUE(result.trades.empty());
    EXPECT_EQ(result.resting_quantity, 0u);              // market orders never rest
    EXPECT_EQ(venue.book().depth_at(Side::Sell, 10090), 10u);
    EXPECT_FALSE(venue.book().contains(4));
}

TEST(VenueTest, MarketOrder_FillsWithinBand) {
    auto venue = venue_with();
    venue.submit(sell(1, B, 10040, 10), 0);
    auto result = venue.submit(market(2, A, Side::Buy, 10), 1);
    ASSERT_EQ(result.trades.size(), 1u);
    EXPECT_EQ(result.trades[0].price, 10040);
    EXPECT_EQ(venue.positions().position(A), 10);
}

// --- cancel ---

TEST(VenueTest, Cancel_ByOwner_NonOwner_Unknown) {
    auto venue = venue_with();
    venue.submit(buy(1, A, 10000, 10), 0);

    EXPECT_EQ(venue.cancel(1, B, 1).status, Venue::Status::NotOwner);
    EXPECT_TRUE(venue.book().contains(1));
    EXPECT_EQ(venue.cancel(1, A, 2).status, Venue::Status::Accepted);
    EXPECT_FALSE(venue.book().contains(1));
    EXPECT_EQ(venue.cancel(1, A, 3).status, Venue::Status::UnknownOrder); // already gone
}

TEST(VenueTest, Cancel_IgnoresRateLimitAndKillSwitchPath) {
    auto limits = default_limits();
    limits.max_orders_per_window = 1;
    auto venue = venue_with(limits);
    venue.submit(buy(1, A, 10000, 10), 0);
    EXPECT_EQ(venue.submit(buy(2, A, 10000, 10), 0).reject_reason, RejectReason::RateLimited);
    EXPECT_EQ(venue.cancel(1, A, 0).status, Venue::Status::Accepted); // a throttled account can still cancel
}

// --- replace ---

TEST(VenueTest, Replace_ExcludesOldQuantityFromExposure) {
    auto limits = default_limits();
    limits.max_long = 100;
    auto venue = venue_with(limits);
    venue.submit(buy(1, A, 10000, 100), 0);

    // Counting the old 100 as well would make this 200 > 100.
    auto moved = venue.replace(1, A, 9990, 100, 1);
    EXPECT_EQ(moved.status, Venue::Status::Accepted);
    EXPECT_EQ(venue.book().get_order(1).price, 9990);

    auto bigger = venue.replace(1, A, 9990, 101, 2);
    EXPECT_EQ(bigger.status, Venue::Status::Rejected);
    EXPECT_EQ(bigger.reject_reason, RejectReason::PositionLimit);
    // Refused replace: the original is exactly as it was.
    EXPECT_EQ(venue.book().get_order(1).quantity, 100u);
    EXPECT_EQ(venue.book().get_order(1).price, 9990);
}

TEST(VenueTest, Replace_NonOwnerAndUnknown) {
    auto venue = venue_with();
    venue.submit(buy(1, A, 10000, 10), 0);
    EXPECT_EQ(venue.replace(1, B, 10000, 5, 1).status, Venue::Status::NotOwner);
    EXPECT_EQ(venue.replace(9, A, 10000, 5, 2).status, Venue::Status::UnknownOrder);
    EXPECT_EQ(venue.book().get_order(1).quantity, 10u);
}

TEST(VenueTest, Replace_BecomesMarketable_UpdatesPositions) {
    auto venue = venue_with();
    venue.submit(sell(1, B, 10010, 10), 0);
    venue.submit(buy(2, A, 9990, 10), 1);
    auto result = venue.replace(2, A, 10010, 10, 2);
    ASSERT_EQ(result.trades.size(), 1u);
    EXPECT_EQ(venue.positions().position(A), 10);
    EXPECT_EQ(venue.positions().position(B), -10);
}

// --- reduce (partial cancel) ---

TEST(VenueTest, Reduce_KeepsQueuePositionAndOpenExposure) {
    auto venue = venue_with();
    venue.submit(buy(1, A, 10000, 10), 0);
    venue.submit(buy(2, A, 10000, 10), 1);

    auto r = venue.reduce(1, A, 4, 2);
    EXPECT_EQ(r.status, Venue::Status::Accepted);
    EXPECT_EQ(r.resting_quantity, 4u);
    EXPECT_EQ(venue.book().orders_at(Side::Buy, 10000), (std::vector<OrderId>{1, 2})); // still first
    EXPECT_EQ(venue.book().open_quantity(A, Side::Buy), 14u);

    // The reduced order is still first in line.
    auto fill = venue.submit(sell(3, B, 10000, 5, TimeInForce::IOC), 3);
    ASSERT_EQ(fill.trades.size(), 2u);
    EXPECT_EQ(fill.trades[0].buy_order_id, 1u);
    EXPECT_EQ(fill.trades[0].quantity, 4u);
    EXPECT_EQ(fill.trades[1].buy_order_id, 2u);
}

TEST(VenueTest, Reduce_SkipsRateLimit) {
    auto limits = default_limits();
    limits.max_orders_per_window = 1;
    auto venue = venue_with(limits);
    venue.submit(buy(1, A, 10000, 10), 0);
    EXPECT_EQ(venue.submit(buy(2, A, 10000, 10), 0).reject_reason, RejectReason::RateLimited);
    EXPECT_EQ(venue.reduce(1, A, 5, 0).status, Venue::Status::Accepted);
}

TEST(VenueTest, Reduce_NonOwnerUnknownAndMalformed) {
    auto venue = venue_with();
    venue.submit(buy(1, A, 10000, 10), 5);
    EXPECT_EQ(venue.reduce(1, B, 5, 6).status, Venue::Status::NotOwner);
    EXPECT_EQ(venue.reduce(9, A, 5, 6).status, Venue::Status::UnknownOrder);
    EXPECT_THROW(venue.reduce(1, A, 0, 6), std::invalid_argument);
    EXPECT_THROW(venue.reduce(1, A, 10, 6), std::invalid_argument); // use cancel to remove it
    EXPECT_THROW(venue.reduce(1, A, 11, 6), std::invalid_argument);
    // Malformed input changes nothing, the clock included: time 6 is still fine.
    EXPECT_THROW(venue.reduce(1, A, 10, 100), std::invalid_argument);
    EXPECT_EQ(venue.book().get_order(1).quantity, 10u);
    EXPECT_EQ(venue.reduce(1, A, 3, 6).status, Venue::Status::Accepted);
}

// --- fail-stop ---

TEST(VenueTest, AccountingOverflow_HaltsVenue_EveryLaterMessageRefused) {
    // Prices at the edge of the range and a one-lot position limit pass
    // registration (each trade fits), but realized P&L compounds: each
    // round trip moves 2 × M between the two accounts, and the third
    // pushes past int64.
    constexpr Price M = checked::kMax / 4;
    VenueConfig config;
    config.reference_seed = 0;
    config.max_abs_price = M;

    RiskLimits limits;
    limits.max_order_quantity = 1;
    limits.max_order_notional = checked::kMax;
    limits.max_long = 1;
    limits.max_short = 1;
    limits.price_band_ticks = std::int64_t{1} << 62;
    limits.max_orders_per_window = 1'000'000;
    limits.rate_window = 1;
    limits.max_loss = checked::kMax;

    Venue venue("EDGE", config);
    venue.register_account(A, limits);
    venue.register_account(B, limits);

    OrderId id = 1;
    Timestamp t = 0;
    Venue::Result last;
    for (int round = 0; round < 3; ++round) {
        ASSERT_EQ(venue.submit(sell(id++, B, -M, 1), t++).status, Venue::Status::Accepted);
        ASSERT_EQ(venue.submit(buy(id++, A, -M, 1), t++).status, Venue::Status::Accepted);
        ASSERT_EQ(venue.submit(sell(id++, A, M, 1), t++).status, Venue::Status::Accepted);
        last = venue.submit(buy(id++, B, M, 1), t++);
        if (round < 2) {
            ASSERT_EQ(last.status, Venue::Status::Accepted) << "round " << round;
        }
    }

    EXPECT_EQ(last.status, Venue::Status::Halted);
    EXPECT_EQ(last.trades.size(), 1u); // what executed is still reported
    EXPECT_TRUE(venue.is_halted());
    EXPECT_EQ(venue.submit(buy(id++, A, 0, 1), t++).status, Venue::Status::Halted);
    EXPECT_EQ(venue.cancel(1, A, t++).status, Venue::Status::Halted);
}

// --- kill switches ---

namespace {

constexpr AccountId C = 3;

Venue venue_with_losses(std::int64_t max_loss_a, Price band = 2000) {
    Venue venue("TEST", default_config());
    auto limits = default_limits();
    limits.price_band_ticks = band;
    auto a_limits = limits;
    a_limits.max_loss = max_loss_a;
    venue.register_account(A, a_limits);
    venue.register_account(B, limits);
    venue.register_account(C, limits);
    return venue;
}

} // namespace

TEST(VenueKillSwitchTest, Manual_CancelsRestingInArrivalOrder_RejectsNew_DisengageRestores) {
    auto venue = venue_with();
    venue.submit(buy(5, A, 9990, 10), 0);
    venue.submit(sell(3, B, 10020, 10), 1);
    venue.submit(sell(4, A, 10030, 10), 2);
    venue.submit(buy(2, A, 9980, 10), 3);

    auto cancelled = venue.engage_kill_switch(A);
    EXPECT_EQ(cancelled, (std::vector<OrderId>{5, 4, 2})); // arrival order, B's order untouched
    EXPECT_TRUE(venue.book().contains(3));
    EXPECT_TRUE(venue.book().orders_of(A).empty());
    EXPECT_TRUE(venue.kill_switch_engaged(A));

    auto refused = venue.submit(buy(6, A, 9990, 10), 4);
    EXPECT_EQ(refused.reject_reason, RejectReason::KillSwitch);
    EXPECT_EQ(venue.submit(buy(7, B, 9990, 10), 5).status, Venue::Status::Accepted); // others unaffected

    venue.disengage_kill_switch(A);
    EXPECT_EQ(venue.submit(buy(8, A, 9990, 10), 6).status, Venue::Status::Accepted);
    EXPECT_FALSE(venue.book().contains(5)); // cancelled orders stay cancelled

    EXPECT_THROW(venue.engage_kill_switch(99), std::invalid_argument);
}

TEST(VenueKillSwitchTest, Global_CancelsEverything_RejectsEveryone) {
    auto venue = venue_with();
    venue.submit(buy(1, A, 9990, 10), 0);
    venue.submit(sell(2, B, 10020, 10), 1);

    auto cancelled = venue.engage_global_kill_switch();
    EXPECT_EQ(cancelled, (std::vector<OrderId>{1, 2}));
    EXPECT_EQ(venue.book().order_count(), 0u);
    EXPECT_EQ(venue.submit(buy(3, B, 9990, 10), 2).reject_reason, RejectReason::KillSwitch);

    venue.disengage_global_kill_switch();
    EXPECT_EQ(venue.submit(buy(4, B, 9990, 10), 3).status, Venue::Status::Accepted);
}

TEST(VenueKillSwitchTest, Auto_UnrelatedTradeMovesMark_KillsThirdAccount) {
    auto venue = venue_with_losses(/*max_loss_a=*/5000);
    venue.submit(sell(1, B, 10000, 10), 0);
    venue.submit(buy(2, A, 10000, 10), 1);  // A long 10 @ 10000
    venue.submit(buy(3, A, 9000, 5), 2);    // A also has a resting bid

    // B and C trade at 9500. A isn't involved, but the mark moves and A is
    // now down 10 × 500 = 5000: its limit.
    venue.submit(sell(4, B, 9500, 5), 3);
    auto result = venue.submit(buy(5, C, 9500, 5), 4);

    ASSERT_EQ(result.trades.size(), 1u);
    EXPECT_EQ(result.killed_accounts, (std::vector<AccountId>{A}));
    EXPECT_EQ(result.kill_cancelled, (std::vector<OrderId>{3}));
    EXPECT_FALSE(venue.book().contains(3)); // gone before the next message
    EXPECT_TRUE(venue.kill_switch_engaged(A));
    EXPECT_FALSE(venue.kill_switch_engaged(B));
    EXPECT_FALSE(venue.kill_switch_engaged(C));
    EXPECT_EQ(venue.submit(sell(6, A, 9500, 10), 5).reject_reason, RejectReason::KillSwitch);
}

TEST(VenueKillSwitchTest, Auto_IsMessageGranular_SweepOfOneAccountCompletes) {
    auto venue = venue_with_losses(/*max_loss_a=*/1000, /*band=*/300);
    venue.submit(buy(1, B, 10000, 10), 0);
    venue.submit(sell(2, A, 10000, 10), 1);  // A short 10 @ 10000
    venue.submit(sell(3, A, 10100, 10), 2);
    venue.submit(sell(4, A, 10200, 10), 3);

    // C sweeps both of A's asks in one message. After the first fill alone
    // A would be at -1000 (its limit), but the check runs once the message
    // is done, so both fills happen.
    auto result = venue.submit(buy(5, C, 10200, 20), 4);
    ASSERT_EQ(result.trades.size(), 2u);
    EXPECT_EQ(result.trades[0].price, 10100);
    EXPECT_EQ(result.trades[1].price, 10200);
    EXPECT_EQ(result.killed_accounts, (std::vector<AccountId>{A}));
    EXPECT_EQ(venue.positions().position(A), -30);
    EXPECT_EQ(venue.positions().total_pnl(A, 10200), -3000);
}

TEST(VenueKillSwitchTest, Auto_CancelsRemainderThatRestedInTheSameMessage) {
    auto venue = venue_with_losses(/*max_loss_a=*/10000);
    venue.submit(sell(1, B, 10000, 10), 0);
    venue.submit(buy(2, A, 10000, 10), 1);  // A long 10 @ 10000
    venue.submit(sell(3, B, 9000, 5), 2);

    // A buys 20 @ 9000: 5 fill at 9000, marking A's 15 at 9000, down
    // 10000 — its limit. The 15 that rested is cancelled by the kill.
    auto result = venue.submit(buy(4, A, 9000, 20), 3);
    ASSERT_EQ(result.trades.size(), 1u);
    EXPECT_EQ(result.resting_quantity, 15u);
    EXPECT_EQ(result.killed_accounts, (std::vector<AccountId>{A}));
    EXPECT_EQ(result.kill_cancelled, (std::vector<OrderId>{4}));
    EXPECT_FALSE(venue.book().contains(4));
    EXPECT_EQ(venue.book().open_quantity(A, Side::Buy), 0u);
}

TEST(VenueKillSwitchTest, Auto_NotTrippedAboveLimit) {
    auto venue = venue_with_losses(/*max_loss_a=*/5001);
    venue.submit(sell(1, B, 10000, 10), 0);
    venue.submit(buy(2, A, 10000, 10), 1);
    venue.submit(sell(3, B, 9500, 5), 2);
    auto result = venue.submit(buy(4, C, 9500, 5), 3); // A at -5000, limit 5001
    EXPECT_TRUE(result.killed_accounts.empty());
    EXPECT_FALSE(venue.kill_switch_engaged(A));
}

// --- review fixes: seed, market price bounds, market FOK ---

TEST(VenueTest, ReferenceSeed_Required_ZeroIsValid) {
    VenueConfig c;
    c.max_abs_price = 1000;
    EXPECT_THROW(Venue("X", c), std::invalid_argument);
    c.reference_seed = 0;
    Venue venue("X", c);
    EXPECT_EQ(venue.reference_price(), 0);
}

namespace {

Venue tight_market_venue(Price seed) {
    VenueConfig c;
    c.reference_seed = seed;
    c.max_abs_price = 100;
    Venue venue("EDGE", c);
    RiskLimits l = default_limits();
    l.price_band_ticks = 10;
    l.max_order_notional = 100; // one unit at |price| 100, but not at 110
    venue.register_account(A, l);
    venue.register_account(B, l);
    return venue;
}

} // namespace

TEST(VenueTest, MarketOrder_RiskCheckedAtClampedProtectionPrice_BothEdges) {
    // Buy: band edge 110 is outside the venue's range; it is sent (and
    // checked) at 100, so the notional cap of 100 passes.
    auto up = tight_market_venue(100);
    up.submit(sell(1, B, 100, 1), 0);
    auto bought = up.submit(market(2, A, Side::Buy, 1), 1);
    EXPECT_EQ(bought.status, Venue::Status::Accepted);
    ASSERT_EQ(bought.trades.size(), 1u);
    EXPECT_EQ(bought.trades[0].price, 100);

    auto down = tight_market_venue(-100);
    down.submit(buy(1, B, -100, 1), 0);
    auto sold = down.submit(market(2, A, Side::Sell, 1), 1);
    EXPECT_EQ(sold.status, Venue::Status::Accepted);
    ASSERT_EQ(sold.trades.size(), 1u);
    EXPECT_EQ(sold.trades[0].price, -100);
}

TEST(VenueTest, MarketOrder_UnknownAccount_StillReportsUnknownAccount) {
    auto venue = venue_with();
    EXPECT_EQ(venue.submit(market(1, 99, Side::Buy, 1), 0).reject_reason, RejectReason::UnknownAccount);
}

TEST(VenueTest, MarketFok_AllOrNothing_MarketIoc_TakesWhatIsThere) {
    auto venue = venue_with();
    venue.submit(sell(1, B, 10010, 5), 0);

    auto fok = venue.submit({2, A, Side::Buy, OrderType::Market, 0, 10, TimeInForce::FOK}, 1);
    EXPECT_EQ(fok.status, Venue::Status::FokUnfilled);
    EXPECT_EQ(venue.book().depth_at(Side::Sell, 10010), 5u);

    auto ioc = venue.submit({3, A, Side::Buy, OrderType::Market, 0, 10, TimeInForce::IOC}, 2);
    ASSERT_EQ(ioc.trades.size(), 1u);
    EXPECT_EQ(ioc.trades[0].quantity, 5u);
    EXPECT_FALSE(venue.book().contains(3));
}

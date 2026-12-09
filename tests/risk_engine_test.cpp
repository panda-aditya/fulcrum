#include "fulcrum/risk_engine.hpp"

#include <gtest/gtest.h>

#include <limits>

using namespace fulcrum;

namespace {

constexpr AccountId kAcct = 7;

RiskLimits default_limits() {
    RiskLimits l;
    l.max_order_quantity = 100;
    l.max_order_notional = 1'000'000; // 100 @ 10000
    l.max_long = 200;
    l.max_short = 150;
    l.price_band_ticks = 50;
    l.max_orders_per_window = 1'000'000; // effectively off unless a test sets it
    l.rate_window = 1'000;
    l.max_loss = 10'000;
    return l;
}

RiskEngine engine_with(const RiskLimits& limits = default_limits()) {
    RiskEngine risk;
    risk.register_account(kAcct, limits);
    return risk;
}

RiskEngine::Order limit(Side side, Price price, Quantity qty, AccountId account = kAcct) {
    return RiskEngine::Order{account, side, OrderType::Limit, price, qty};
}

RiskEngine::Order market(Side side, Quantity qty) {
    return RiskEngine::Order{kAcct, side, OrderType::Market, 0, qty};
}

RiskEngine::Snapshot snapshot(std::optional<Price> reference = Price{10000}) {
    RiskEngine::Snapshot s;
    s.reference = reference;
    return s;
}

} // namespace

// --- registration and malformed input ---

TEST(RiskEngineTest, UnregisteredAccount_Rejected) {
    RiskEngine risk;
    EXPECT_EQ(risk.check(limit(Side::Buy, 10000, 10, 99), 0, snapshot()), RejectReason::UnknownAccount);
    EXPECT_FALSE(risk.is_registered(99));
}

TEST(RiskEngineTest, Register_InvalidOrDuplicate_Throws) {
    RiskEngine risk;
    auto bad = default_limits();
    bad.max_short = 0;
    EXPECT_THROW(risk.register_account(1, bad), std::invalid_argument);
    bad = default_limits();
    bad.max_order_quantity = static_cast<Quantity>(std::numeric_limits<std::int64_t>::max()) + 1;
    EXPECT_THROW(risk.register_account(1, bad), std::invalid_argument);
    EXPECT_FALSE(risk.is_registered(1));

    risk.register_account(1, default_limits());
    EXPECT_THROW(risk.register_account(1, default_limits()), std::invalid_argument);
}

TEST(RiskEngineTest, MalformedInput_Throws) {
    auto risk = engine_with();
    EXPECT_THROW(risk.check(limit(Side::Buy, 10000, 10), -1, snapshot()), std::invalid_argument);
    EXPECT_THROW(risk.check(limit(Side::Buy, 10000, 0), 0, snapshot()), std::invalid_argument);
    risk.check(limit(Side::Buy, 10000, 10), 500, snapshot());
    EXPECT_NO_THROW(risk.check(limit(Side::Buy, 10000, 10), 500, snapshot())); // equal is fine
    EXPECT_THROW(risk.check(limit(Side::Buy, 10000, 10), 499, snapshot()), std::invalid_argument);
}

TEST(RiskEngineTest, OrderWithinEveryLimit_Passes) {
    auto risk = engine_with();
    EXPECT_EQ(risk.check(limit(Side::Buy, 10000, 50), 0, snapshot()), std::nullopt);
    EXPECT_EQ(risk.check(limit(Side::Sell, 10000, 50), 0, snapshot()), std::nullopt);
}

// --- kill switch ---

TEST(RiskEngineTest, KillSwitch_AccountAndGlobal) {
    auto risk = engine_with();
    risk.register_account(8, default_limits());

    risk.engage_kill_switch(kAcct);
    EXPECT_EQ(risk.check(limit(Side::Buy, 10000, 10), 0, snapshot()), RejectReason::KillSwitch);
    EXPECT_EQ(risk.check(limit(Side::Buy, 10000, 10, 8), 0, snapshot()), std::nullopt); // other account unaffected
    risk.disengage_kill_switch(kAcct);
    EXPECT_EQ(risk.check(limit(Side::Buy, 10000, 10), 0, snapshot()), std::nullopt);

    risk.engage_global_kill_switch();
    EXPECT_TRUE(risk.kill_switch_engaged(8));
    EXPECT_EQ(risk.check(limit(Side::Buy, 10000, 10, 8), 0, snapshot()), RejectReason::KillSwitch);
    risk.disengage_global_kill_switch();
    EXPECT_FALSE(risk.kill_switch_engaged(8));

    EXPECT_THROW(risk.engage_kill_switch(99), std::invalid_argument);
}

TEST(RiskEngineTest, KillSwitch_DoesNotConsumeRateBudget) {
    auto limits = default_limits();
    limits.max_orders_per_window = 1;
    auto risk = engine_with(limits);

    risk.engage_kill_switch(kAcct);
    for (int i = 0; i < 5; ++i) {
        EXPECT_EQ(risk.check(limit(Side::Buy, 10000, 10), 0, snapshot()), RejectReason::KillSwitch);
    }
    risk.disengage_kill_switch(kAcct);
    EXPECT_EQ(risk.check(limit(Side::Buy, 10000, 10), 0, snapshot()), std::nullopt);
}

// --- rate limit ---

TEST(RiskEngineTest, Rate_NthPassesNPlusOneRejected_WindowEdgeExclusive) {
    auto limits = default_limits();
    limits.max_orders_per_window = 3;
    limits.rate_window = 1000;
    auto risk = engine_with(limits);

    EXPECT_EQ(risk.check(limit(Side::Buy, 10000, 1), 100, snapshot()), std::nullopt);
    EXPECT_EQ(risk.check(limit(Side::Buy, 10000, 1), 200, snapshot()), std::nullopt);
    EXPECT_EQ(risk.check(limit(Side::Buy, 10000, 1), 300, snapshot()), std::nullopt);
    EXPECT_EQ(risk.check(limit(Side::Buy, 10000, 1), 1099, snapshot()), RejectReason::RateLimited);
    // The window is (now - 1000, now]: at 1100, the message at 100 is
    // exactly 1000 old and drops out.
    EXPECT_EQ(risk.check(limit(Side::Buy, 10000, 1), 1100, snapshot()), std::nullopt);
    EXPECT_EQ(risk.check(limit(Side::Buy, 10000, 1), 1100, snapshot()), RejectReason::RateLimited);
}

TEST(RiskEngineTest, Rate_SameTimestampRepeated) {
    auto limits = default_limits();
    limits.max_orders_per_window = 2;
    auto risk = engine_with(limits);
    EXPECT_EQ(risk.check(limit(Side::Buy, 10000, 1), 5, snapshot()), std::nullopt);
    EXPECT_EQ(risk.check(limit(Side::Buy, 10000, 1), 5, snapshot()), std::nullopt);
    EXPECT_EQ(risk.check(limit(Side::Buy, 10000, 1), 5, snapshot()), RejectReason::RateLimited);
}

TEST(RiskEngineTest, Rate_LaterRejectionsStillCount_RateRejectionsDoNot) {
    auto limits = default_limits();
    limits.max_orders_per_window = 2;
    auto risk = engine_with(limits);

    // Rejected for size, but it reached the rate check, so it counts.
    EXPECT_EQ(risk.check(limit(Side::Buy, 10000, 500), 0, snapshot()), RejectReason::OrderQuantity);
    EXPECT_EQ(risk.check(limit(Side::Buy, 10000, 1), 0, snapshot()), std::nullopt);
    // Rate-limited messages don't extend the throttle.
    EXPECT_EQ(risk.check(limit(Side::Buy, 10000, 1), 999, snapshot()), RejectReason::RateLimited);
    EXPECT_EQ(risk.check(limit(Side::Buy, 10000, 1), 999, snapshot()), RejectReason::RateLimited);
    EXPECT_EQ(risk.check(limit(Side::Buy, 10000, 1), 1000, snapshot()), std::nullopt);
}

TEST(RiskEngineTest, Rate_IsPerAccount) {
    auto limits = default_limits();
    limits.max_orders_per_window = 1;
    auto risk = engine_with(limits);
    risk.register_account(8, limits);
    EXPECT_EQ(risk.check(limit(Side::Buy, 10000, 1), 0, snapshot()), std::nullopt);
    EXPECT_EQ(risk.check(limit(Side::Buy, 10000, 1, 8), 0, snapshot()), std::nullopt);
    EXPECT_EQ(risk.check(limit(Side::Buy, 10000, 1), 0, snapshot()), RejectReason::RateLimited);
}

// --- order size ---

TEST(RiskEngineTest, OrderQuantity_Boundary) {
    auto risk = engine_with();
    EXPECT_EQ(risk.check(limit(Side::Buy, 10000, 100), 0, snapshot()), std::nullopt);
    EXPECT_EQ(risk.check(limit(Side::Buy, 10000, 101), 0, snapshot()), RejectReason::OrderQuantity);
}

// --- reference price and price band ---

TEST(RiskEngineTest, NoReference_RejectsLimitAndMarket) {
    auto risk = engine_with();
    EXPECT_EQ(risk.check(limit(Side::Buy, 10000, 10), 0, snapshot(std::nullopt)), RejectReason::NoReferencePrice);
    EXPECT_EQ(risk.check(market(Side::Sell, 10), 0, snapshot(std::nullopt)), RejectReason::NoReferencePrice);
}

TEST(RiskEngineTest, PriceBand_BoundaryBothSides) {
    auto risk = engine_with(); // reference 10000, band 50
    EXPECT_EQ(risk.check(limit(Side::Buy, 10050, 10), 0, snapshot()), std::nullopt);
    EXPECT_EQ(risk.check(limit(Side::Buy, 10051, 10), 0, snapshot()), RejectReason::PriceBand);
    EXPECT_EQ(risk.check(limit(Side::Sell, 9950, 10), 0, snapshot()), std::nullopt);
    EXPECT_EQ(risk.check(limit(Side::Sell, 9949, 10), 0, snapshot()), RejectReason::PriceBand);
    // A far-away price on the passive side is still outside the band.
    EXPECT_EQ(risk.check(limit(Side::Buy, 9000, 10), 0, snapshot()), RejectReason::PriceBand);
}

TEST(RiskEngineTest, PriceBand_ExtremePrices_RejectedNotOverflowed) {
    auto risk = engine_with();
    const Price huge = std::numeric_limits<Price>::max();
    EXPECT_EQ(risk.check(limit(Side::Buy, huge, 1), 0, snapshot(Price{-10})), RejectReason::PriceBand);
    EXPECT_EQ(risk.check(limit(Side::Sell, std::numeric_limits<Price>::min(), 1), 0, snapshot()),
              RejectReason::PriceBand);
}

TEST(RiskEngineTest, MarketProtectionPrice_IsBandEdge) {
    auto risk = engine_with();
    EXPECT_EQ(risk.market_protection_price(kAcct, Side::Buy, Price{10000}), Price{10050});
    EXPECT_EQ(risk.market_protection_price(kAcct, Side::Sell, Price{10000}), Price{9950});
    EXPECT_EQ(risk.market_protection_price(kAcct, Side::Buy, std::nullopt), std::nullopt);
}

// --- notional ---

TEST(RiskEngineTest, Notional_BoundaryAtLimitPrice) {
    auto limits = default_limits();
    limits.max_order_notional = 10'000 * 50; // 50 @ 10000
    auto risk = engine_with(limits);
    EXPECT_EQ(risk.check(limit(Side::Buy, 10000, 50), 0, snapshot()), std::nullopt);
    EXPECT_EQ(risk.check(limit(Side::Buy, 10001, 50), 0, snapshot()), RejectReason::OrderNotional);
}

TEST(RiskEngineTest, Notional_MarketOrderUsesProtectionPrice) {
    auto limits = default_limits();
    limits.max_order_notional = 10'050 * 10; // a market buy of 10 is priced at 10050
    auto risk = engine_with(limits);
    EXPECT_EQ(risk.check(market(Side::Buy, 10), 0, snapshot()), std::nullopt);
    EXPECT_EQ(risk.check(market(Side::Buy, 11), 0, snapshot()), RejectReason::OrderNotional);
}

TEST(RiskEngineTest, Notional_StaleBidAboveSellLimit_UsesTheBid) {
    // Reference 100, band 5: a sell at 95 passes the band, but a stale
    // bid at 150 means it would execute at 150. Notional must use 150.
    auto limits = default_limits();
    limits.price_band_ticks = 5;
    limits.max_order_notional = 100 * 10;
    auto risk = engine_with(limits);
    auto s = snapshot(Price{100});
    s.best_bid = 150;
    EXPECT_EQ(risk.check(limit(Side::Sell, 95, 10), 0, s), RejectReason::OrderNotional);
    s.best_bid = 94; // doesn't cross: the sell would rest and fill at 95
    EXPECT_EQ(risk.check(limit(Side::Sell, 95, 10), 0, s), std::nullopt);
}

TEST(RiskEngineTest, Notional_NegativePrices_UseLargestAbsoluteExecutablePrice) {
    auto limits = default_limits();
    limits.price_band_ticks = 10;
    limits.max_order_notional = 8 * 10;
    auto risk = engine_with(limits);

    // Buy limit 3 with the best ask at -8: it could fill anywhere in
    // [-8, 3], and |-8| is the largest. 8 × 10 = 80 is exactly the cap.
    auto s = snapshot(Price{-5});
    s.best_ask = -8;
    EXPECT_EQ(risk.check(limit(Side::Buy, 3, 10), 0, s), std::nullopt);
    EXPECT_EQ(risk.check(limit(Side::Buy, 3, 11), 0, s), RejectReason::OrderNotional);

    // Sell limit -9 with the best bid at 2: range [-9, 2], worst |-9| = 9.
    auto s2 = snapshot(Price{-5});
    s2.best_bid = 2;
    EXPECT_EQ(risk.check(limit(Side::Sell, -9, 10), 0, s2), RejectReason::OrderNotional);
}

TEST(RiskEngineTest, Notional_HugeValues_RejectedNotOverflowed) {
    auto limits = default_limits();
    limits.max_order_quantity = 1'000'000;
    limits.price_band_ticks = std::numeric_limits<Price>::max() / 4;
    auto risk = engine_with(limits);
    // (2^62) × 1'000'000 would overflow int64; the check divides instead.
    EXPECT_EQ(risk.check(limit(Side::Buy, Price{1} << 61, 1'000'000), 0, snapshot(Price{1} << 61)),
              RejectReason::OrderNotional);
}

// --- worst-case position ---

TEST(RiskEngineTest, Position_BuyCountsPositionAndOpenBuys) {
    auto risk = engine_with(); // max_long 200
    auto s = snapshot();
    s.position = 60;
    s.open_buy = 90;
    s.open_sell = 1000; // open sells never offset a buy's worst case
    EXPECT_EQ(risk.check(limit(Side::Buy, 10000, 50), 0, s), std::nullopt);         // 60 + 90 + 50 = 200
    EXPECT_EQ(risk.check(limit(Side::Buy, 10000, 51), 0, s), RejectReason::PositionLimit);
}

TEST(RiskEngineTest, Position_SellCountsPositionAndOpenSells) {
    auto risk = engine_with(); // max_short 150
    auto s = snapshot();
    s.position = -40;
    s.open_sell = 60;
    s.open_buy = 1000;
    EXPECT_EQ(risk.check(limit(Side::Sell, 10000, 50), 0, s), std::nullopt);         // -40 - 60 - 50 = -150
    EXPECT_EQ(risk.check(limit(Side::Sell, 10000, 51), 0, s), RejectReason::PositionLimit);
}

TEST(RiskEngineTest, Position_ClosingTradeFromBeyondLimit_SellAllowed) {
    // A long already at the cap can still sell down.
    auto risk = engine_with();
    auto s = snapshot();
    s.position = 200;
    EXPECT_EQ(risk.check(limit(Side::Sell, 10000, 100), 0, s), std::nullopt);
    EXPECT_EQ(risk.check(limit(Side::Buy, 10000, 1), 0, s), RejectReason::PositionLimit);
}

TEST(RiskEngineTest, Position_MarketOrderCountsFullQuantity) {
    auto risk = engine_with();
    auto s = snapshot();
    s.position = 150;
    EXPECT_EQ(risk.check(market(Side::Buy, 50), 0, s), std::nullopt);
    EXPECT_EQ(risk.check(market(Side::Buy, 51), 0, s), RejectReason::PositionLimit);
}

// --- precedence ---

TEST(RiskEngineTest, Precedence_FirstFailingCheckIsReported) {
    auto limits = default_limits();
    limits.max_order_notional = 10'000; // tiny
    auto risk = engine_with(limits);
    auto s = snapshot();
    s.position = 1000; // far past max_long

    // Too big, outside the band, over notional and over position: size wins.
    EXPECT_EQ(risk.check(limit(Side::Buy, 20000, 500), 0, s), RejectReason::OrderQuantity);
    // Outside the band, over notional and position: band wins.
    EXPECT_EQ(risk.check(limit(Side::Buy, 20000, 50), 0, s), RejectReason::PriceBand);
    // Over notional and position: notional wins.
    EXPECT_EQ(risk.check(limit(Side::Buy, 10000, 50), 0, s), RejectReason::OrderNotional);
    // Only position.
    EXPECT_EQ(risk.check(limit(Side::Buy, 10000, 1), 0, s), RejectReason::PositionLimit);
    // No reference beats band, notional and position.
    EXPECT_EQ(risk.check(limit(Side::Buy, 20000, 50), 0, snapshot(std::nullopt)), RejectReason::NoReferencePrice);
}

TEST(RiskEngineTest, ToString_NamesEveryReason) {
    EXPECT_STREQ(to_string(RejectReason::PositionLimit), "PositionLimit");
    EXPECT_STREQ(to_string(RejectReason::RateLimited), "RateLimited");
    EXPECT_STREQ(to_string(RejectReason::NoReferencePrice), "NoReferencePrice");
}

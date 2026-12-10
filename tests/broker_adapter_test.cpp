#include "fulcrum/broker/broker_adapter.hpp"

#include "broker_fakes.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <limits>

namespace fulcrum::broker {
namespace {

using testing::FakeBroker;
using Status = BrokerAdapter::SubmitOutcome::Status;
using State = BrokerAdapter::OrderState;

constexpr Price kDollar = 10'000; // ticks
constexpr Price k100 = 100 * kDollar;

RiskLimits limits() {
    RiskLimits l;
    l.max_order_quantity = 1'000;
    l.max_order_notional = std::int64_t{1} << 50;
    l.max_long = 100;
    l.max_short = 100;
    l.price_band_ticks = 10 * kDollar;
    l.max_orders_per_window = 1'000;
    l.rate_window = 1'000'000'000;
    l.max_loss = std::int64_t{1} << 40;
    return l;
}

AdapterConfig config(RiskLimits l = limits()) {
    AdapterConfig c;
    c.symbol = "SPY";
    c.max_abs_price = 100'000 * kDollar;
    c.limits = l;
    c.unknown_grace = 1'000;
    return c;
}

bool contains(const std::vector<std::string>& log, const std::string& prefix) {
    return std::any_of(log.begin(), log.end(), [&](const std::string& s) { return s.rfind(prefix, 0) == 0; });
}

std::size_t count_prefix(const std::vector<std::string>& log, const std::string& prefix) {
    return static_cast<std::size_t>(
        std::count_if(log.begin(), log.end(), [&](const std::string& s) { return s.rfind(prefix, 0) == 0; }));
}

// A started adapter with a $99.99 / $100.01 quote.
struct BrokerAdapterTest : ::testing::Test {
    FakeBroker broker;
    std::unique_ptr<BrokerAdapter> adapter;
    Timestamp t = 1'000;

    void SetUp() override { make(limits()); }

    void make(RiskLimits l) {
        adapter = std::make_unique<BrokerAdapter>(config(l), broker);
        ASSERT_TRUE(adapter->start(tick())) << adapter->start_failure();
        adapter->update_quote(k100 - 100, k100 + 100, tick());
    }
    Timestamp tick() { return t += 10; }

    BrokerAdapter::SubmitOutcome buy(OrderId id, Quantity qty, Price price = k100) {
        return adapter->submit(id, Side::Buy, OrderType::Limit, price, qty, TimeInForce::GTC, tick());
    }
    BrokerAdapter::SubmitOutcome sell(OrderId id, Quantity qty, Price price = k100) {
        return adapter->submit(id, Side::Sell, OrderType::Limit, price, qty, TimeInForce::GTC, tick());
    }
    void poll() { adapter->poll(tick()); }
    const BrokerAdapter::TrackedOrder& order(OrderId id) { return *adapter->find(id); }
};

// ------------------------------------------------------------- config, start

TEST(BrokerAdapterConfig, RejectsBadBounds) {
    FakeBroker broker;
    AdapterConfig c = config();
    c.max_abs_price = 0;
    EXPECT_THROW(BrokerAdapter(c, broker), std::invalid_argument);
    c = config();
    c.limits.max_long = (std::int64_t{1} << 31) + 1;
    EXPECT_THROW(BrokerAdapter(c, broker), std::invalid_argument);
    c = config();
    c.max_abs_price = std::numeric_limits<std::int64_t>::max() / 4;
    EXPECT_THROW(BrokerAdapter(c, broker), std::invalid_argument); // 100 shares x that price overflows the bound
    c = config();
    c.limits.max_loss = 0;
    EXPECT_THROW(BrokerAdapter(c, broker), std::invalid_argument);
}

TEST(BrokerAdapterStart, RefusesUnlessFlatWithNoOpenOrders) {
    FakeBroker broker;
    broker.extra_position = 90; // 90 SPY already held
    BrokerAdapter a(config(), broker);
    EXPECT_FALSE(a.start(1));
    EXPECT_NE(a.start_failure().find("position 90"), std::string::npos);
    EXPECT_EQ(a.submit(1, Side::Buy, OrderType::Limit, k100, 20, TimeInForce::GTC, 2).refusal, Refusal::NotStarted);
    EXPECT_FALSE(contains(broker.log, "submit"));

    broker.extra_position = 0;
    broker.extra_open_orders = 1;
    EXPECT_FALSE(a.start(3));
    broker.extra_open_orders = 0;
    broker.baseline_down = true;
    EXPECT_FALSE(a.start(4));
    broker.baseline_down = false;
    EXPECT_TRUE(a.start(5));
}

TEST(BrokerAdapterStart, OlderFillsAreNotBooked) {
    FakeBroker broker;
    broker.foreign_fill("AAPL", Side::Buy, 5, 150 * kDollar); // history from before this session
    BrokerAdapter a(config(), broker);
    ASSERT_TRUE(a.start(1));
    EXPECT_EQ(a.state().fill_cursor, "a000001");
    a.poll(2);
    EXPECT_EQ(a.state().fills_applied, 0u);
}

// ------------------------------------------------------------- refusals, risk

TEST_F(BrokerAdapterTest, LocalRefusalsNeverReachTheBroker) {
    EXPECT_EQ(adapter->submit(1, Side::Buy, OrderType::Market, 0, 1, TimeInForce::GTC, tick()).refusal,
              Refusal::MarketOrder);
    EXPECT_EQ(adapter->submit(2, Side::Buy, OrderType::Limit, k100, 1, TimeInForce::FOK, tick()).refusal,
              Refusal::FillOrKill);
    EXPECT_EQ(buy(3, 1, k100 + 50).refusal, Refusal::IllegalPrice); // $100.005
    EXPECT_EQ(buy(4, 0).refusal, Refusal::ZeroQuantity);
    EXPECT_EQ(buy(5, 1).status, Status::Sent);
    EXPECT_EQ(buy(5, 1).refusal, Refusal::DuplicateId);
    EXPECT_EQ(count_prefix(broker.log, "submit"), 1u);
}

TEST_F(BrokerAdapterTest, SubPennyLimitBelowOneDollar) {
    adapter->update_quote(9'990, 10'010, tick()); // $0.999 / $1.001
    EXPECT_EQ(buy(1, 1, 9'999).status, Status::Sent); // $0.9999 is legal
    EXPECT_EQ(buy(2, 1, 10'001).refusal, Refusal::IllegalPrice); // $1.0001 is not
}

TEST_F(BrokerAdapterTest, RiskRejectsNeverReachTheBroker) {
    EXPECT_EQ(buy(1, 101).risk_reason, RejectReason::PositionLimit);
    EXPECT_EQ(buy(2, 1, k100 + 11 * kDollar).risk_reason, RejectReason::PriceBand);
    EXPECT_EQ(buy(3, 1, config().max_abs_price + kDollar).risk_reason, RejectReason::PriceOutOfRange);
    EXPECT_FALSE(contains(broker.log, "submit"));
}

TEST(BrokerAdapterRisk, NoReferenceWithoutQuoteOrFill) {
    FakeBroker broker;
    BrokerAdapter a(config(), broker);
    ASSERT_TRUE(a.start(1));
    EXPECT_EQ(a.submit(1, Side::Buy, OrderType::Limit, k100, 1, TimeInForce::GTC, 2).risk_reason,
              RejectReason::NoReferencePrice);
}

// ------------------------------------------------------------- fills

TEST_F(BrokerAdapterTest, PartialThenFullFillsUpdatePositionAndRelease) {
    ASSERT_EQ(buy(1, 10).status, Status::Sent);
    EXPECT_EQ(adapter->state().open_buy, 10u);
    broker.execute("fulcrum-1", 4, k100);
    poll();
    EXPECT_EQ(adapter->positions().position(1), 4);
    EXPECT_EQ(adapter->state().open_buy, 6u);
    EXPECT_EQ(order(1).state, State::Working);
    broker.execute("fulcrum-1", 6, k100 - 100);
    poll();
    EXPECT_EQ(adapter->positions().position(1), 10);
    EXPECT_EQ(adapter->positions().cost_basis(1), 4 * k100 + 6 * (k100 - 100));
    EXPECT_EQ(adapter->state().open_buy, 0u);
    EXPECT_EQ(order(1).state, State::Done);

    // Close at a profit: realized P&L in tick·share units.
    ASSERT_EQ(sell(2, 10, k100 + 100).status, Status::Sent);
    broker.execute("fulcrum-2", 10, k100 + 100);
    poll();
    EXPECT_EQ(adapter->positions().position(1), 0);
    EXPECT_EQ(adapter->positions().realized_pnl(1), 4 * 100 + 6 * 200);
}

TEST_F(BrokerAdapterTest, RepeatedPollsAndResentFillsBookOnce) {
    ASSERT_EQ(buy(1, 10).status, Status::Sent);
    broker.execute("fulcrum-1", 10, k100);
    poll();
    poll();
    broker.ignore_cursor = true; // the feed resends everything
    poll();
    EXPECT_EQ(adapter->positions().position(1), 10);
    EXPECT_EQ(adapter->state().fills_applied, 1u);
}

TEST_F(BrokerAdapterTest, StatusAheadOfFillsKeepsTheDifferenceReserved) {
    ASSERT_EQ(buy(1, 100).status, Status::Sent);
    broker.execute("fulcrum-1", 100, k100, /*publish=*/false); // status says filled, feed has nothing
    poll();
    EXPECT_TRUE(order(1).broker_terminal);
    EXPECT_EQ(order(1).booked, 0u);
    EXPECT_EQ(adapter->state().open_buy, 100u);
    // Releasing it here would let this through: position 0 + open 0 + 1 <= 100.
    EXPECT_EQ(buy(2, 1).risk_reason, RejectReason::PositionLimit);

    broker.publish_pending();
    poll();
    EXPECT_EQ(order(1).state, State::Done);
    EXPECT_EQ(adapter->positions().position(1), 100);
    EXPECT_EQ(buy(3, 1).risk_reason, RejectReason::PositionLimit);
}

TEST_F(BrokerAdapterTest, CanceledAfterPartialFillReservesTheUnbookedPart) {
    ASSERT_EQ(buy(1, 100).status, Status::Sent);
    broker.execute("fulcrum-1", 40, k100, /*publish=*/false);
    broker.set_status("fulcrum-1", BrokerOrderStatus::Canceled);
    poll();
    EXPECT_EQ(order(1).broker_filled, 40u);
    EXPECT_EQ(adapter->state().open_buy, 40u);
    EXPECT_EQ(buy(2, 61).risk_reason, RejectReason::PositionLimit);
    EXPECT_EQ(buy(3, 60).status, Status::Sent);
    broker.publish_pending();
    poll();
    EXPECT_EQ(order(1).state, State::Done);
    EXPECT_EQ(adapter->positions().position(1), 40);
}

TEST_F(BrokerAdapterTest, FillsApplyInTheBrokersOrderAcrossPages) {
    broker.page_size = 2;
    make(limits()); // restart with the smaller pages
    ASSERT_EQ(buy(1, 50).status, Status::Sent);
    ASSERT_EQ(sell(2, 50, k100 - 100).status, Status::Sent);
    // Same instant at the broker; the activity ids give the order.
    broker.execute("fulcrum-1", 30, k100);
    broker.execute("fulcrum-2", 20, k100 - 100);
    broker.execute("fulcrum-1", 20, k100 - 200);
    broker.execute("fulcrum-2", 30, k100 - 300);
    poll(); // two full pages, then an empty one

    PositionKeeper expected;
    expected.apply_fill(1, Side::Buy, k100, 30);
    expected.apply_fill(1, Side::Sell, k100 - 100, 20);
    expected.apply_fill(1, Side::Buy, k100 - 200, 20);
    expected.apply_fill(1, Side::Sell, k100 - 300, 30);
    EXPECT_EQ(adapter->positions().position(1), expected.position(1));
    EXPECT_EQ(adapter->positions().realized_pnl(1), expected.realized_pnl(1));
    EXPECT_EQ(adapter->positions().cost_basis(1), expected.cost_basis(1));
    EXPECT_EQ(adapter->state().fill_cursor, broker.feed.back().activity_id);
    EXPECT_GE(count_prefix(broker.log, "fills_after"), 3u);
}

TEST_F(BrokerAdapterTest, FeedOutageResumesFromTheCursor) {
    ASSERT_EQ(buy(1, 10).status, Status::Sent);
    broker.execute("fulcrum-1", 3, k100);
    poll();
    const std::string cursor = adapter->state().fill_cursor;
    broker.feed_down = true;
    broker.execute("fulcrum-1", 7, k100);
    poll();
    EXPECT_EQ(adapter->state().fill_cursor, cursor);
    EXPECT_EQ(adapter->positions().position(1), 3);
    broker.feed_down = false;
    poll();
    EXPECT_EQ(adapter->positions().position(1), 10);
    EXPECT_TRUE(contains(broker.log, "fills_after " + cursor));
}

// ------------------------------------------------------------- ambiguous submits

TEST_F(BrokerAdapterTest, LostAnswerStaysReservedUntilLookupSettlesIt) {
    broker.submit_modes = {FakeBroker::SubmitMode::AcceptButLoseAnswer};
    EXPECT_EQ(buy(1, 100).status, Status::Ambiguous);
    EXPECT_EQ(order(1).state, State::Unknown);
    EXPECT_EQ(adapter->state().open_buy, 100u);

    broker.lookup_down = true;
    EXPECT_EQ(buy(2, 1).refusal, Refusal::Unreconciled);
    broker.lookup_down = false;
    // The lookup finds it live, so the second 100 would breach the limit.
    EXPECT_EQ(buy(3, 1).risk_reason, RejectReason::PositionLimit);
    EXPECT_EQ(order(1).state, State::Working);
    EXPECT_EQ(order(1).broker_order_id, "b1");
    EXPECT_EQ(count_prefix(broker.log, "submit"), 1u);
}

TEST_F(BrokerAdapterTest, LostRequestStaysReservedUntilReleased) {
    broker.submit_modes = {FakeBroker::SubmitMode::LoseRequest};
    EXPECT_EQ(buy(1, 100).status, Status::Ambiguous);
    t += 1'000'000; // long after, still not there
    EXPECT_EQ(buy(2, 100).refusal, Refusal::Unreconciled);
    poll();
    EXPECT_EQ(order(1).state, State::Unknown);
    EXPECT_EQ(adapter->state().open_buy, 100u);
    EXPECT_EQ(count_prefix(broker.log, "submit fulcrum-1"), 1u); // never sent again

    // The operator's release: a fresh lookup finds nothing, so it goes.
    EXPECT_TRUE(adapter->release_unknown(1, tick()));
    EXPECT_EQ(order(1).state, State::Rejected);
    EXPECT_EQ(adapter->state().released_unknowns, 1u);
    EXPECT_EQ(buy(3, 100).status, Status::Sent);
}

TEST_F(BrokerAdapterTest, ReleaseIsRefusedUnlessTheBrokerSaysNotFound) {
    broker.submit_modes = {FakeBroker::SubmitMode::LoseRequest};
    ASSERT_EQ(buy(1, 100).status, Status::Ambiguous);
    EXPECT_FALSE(adapter->release_unknown(1, tick())); // too soon
    t += 1'000;
    broker.lookup_down = true;
    EXPECT_FALSE(adapter->release_unknown(1, tick())); // no answer is not "not found"
    EXPECT_EQ(order(1).state, State::Unknown);
    EXPECT_FALSE(adapter->release_unknown(2, tick())); // no such order
}

TEST_F(BrokerAdapterTest, ReleaseOfAnOrderThatTurnsUpSettlesItInstead) {
    broker.submit_modes = {FakeBroker::SubmitMode::AcceptButLoseAnswer};
    ASSERT_EQ(buy(1, 100).status, Status::Ambiguous);
    broker.lookup_down = true;
    t += 1'000;
    poll();
    broker.lookup_down = false;
    EXPECT_FALSE(adapter->release_unknown(1, tick()));
    EXPECT_EQ(order(1).state, State::Working);
    EXPECT_EQ(adapter->state().open_buy, 100u);
}

TEST_F(BrokerAdapterTest, SlowOrderFoundAfterAnEarlyMissStaysReserved) {
    broker.submit_modes = {FakeBroker::SubmitMode::LoseRequest};
    ASSERT_EQ(buy(1, 100).status, Status::Ambiguous);
    EXPECT_EQ(buy(2, 100).refusal, Refusal::Unreconciled); // lookup: 404
    // The broker shows it after all (it was still being accepted).
    broker.orders["fulcrum-1"].report =
        OrderReport{"late", "fulcrum-1", "SPY", Side::Buy, 100, 0, BrokerOrderStatus::New};
    broker.client_of["late"] = "fulcrum-1";
    t += 1'000;
    EXPECT_EQ(buy(3, 1).risk_reason, RejectReason::PositionLimit);
    EXPECT_EQ(order(1).state, State::Working);
}

TEST_F(BrokerAdapterTest, FillForAnUnsettledSubmitWaits) {
    broker.submit_modes = {FakeBroker::SubmitMode::AcceptButLoseAnswer};
    ASSERT_EQ(buy(1, 10).status, Status::Ambiguous);
    broker.execute("fulcrum-1", 10, k100);
    broker.lookup_down = true;
    poll();
    EXPECT_EQ(adapter->state().fills_applied, 0u);
    EXPECT_TRUE(adapter->state().unexplained_fills.empty());
    broker.lookup_down = false;
    poll();
    EXPECT_EQ(adapter->positions().position(1), 10);
    EXPECT_TRUE(adapter->state().unexplained_fills.empty());
    EXPECT_FALSE(adapter->state().kill_switch);
}

TEST_F(BrokerAdapterTest, BrokerRejectReleases) {
    broker.submit_modes = {FakeBroker::SubmitMode::Reject};
    const auto r = buy(1, 100);
    EXPECT_EQ(r.status, Status::BrokerRejected);
    EXPECT_EQ(r.broker_message, "insufficient buying power");
    EXPECT_EQ(adapter->state().open_buy, 0u);
}

// ------------------------------------------------------------- unexplained, kill, loss, halt

TEST_F(BrokerAdapterTest, UnexplainedFillIsBookedAndEngagesTheKillSwitch) {
    ASSERT_EQ(buy(1, 10).status, Status::Sent);
    broker.foreign_fill("AAPL", Side::Buy, 5, 150 * kDollar); // other symbol: ignored
    broker.foreign_fill("SPY", Side::Sell, 3, k100);
    poll();
    const auto s = adapter->state();
    EXPECT_EQ(s.position, -3);
    ASSERT_EQ(s.unexplained_fills.size(), 1u);
    EXPECT_EQ(s.unexplained_fills[0].symbol, "SPY");
    EXPECT_TRUE(s.kill_switch);
    EXPECT_TRUE(contains(broker.log, "cancel b1"));
    EXPECT_EQ(buy(2, 1).risk_reason, RejectReason::KillSwitch);
}

TEST_F(BrokerAdapterTest, OverfillOfAnOrderIsUnexplained) {
    ASSERT_EQ(buy(1, 10).status, Status::Sent);
    broker.execute("fulcrum-1", 12, k100);
    poll();
    EXPECT_EQ(adapter->positions().position(1), 12);
    EXPECT_EQ(adapter->state().unexplained_fills.size(), 1u);
    EXPECT_TRUE(adapter->state().kill_switch);
}

TEST_F(BrokerAdapterTest, KillSwitchCancelsLiveOrdersAndDropsHeldReplacements) {
    ASSERT_EQ(buy(1, 10).status, Status::Sent);
    ASSERT_EQ(buy(2, 10, k100 - 100).status, Status::Sent);
    broker.cancel_down = true; // so the replacement stays held
    ASSERT_EQ(adapter->replace(2, 3, k100 - 200, 10, tick()).status, Status::Queued);
    EXPECT_EQ(order(3).state, State::AwaitingOriginal);
    broker.cancel_down = false;
    adapter->engage_kill_switch(tick());
    EXPECT_EQ(order(3).state, State::NotSent);
    EXPECT_TRUE(contains(broker.log, "cancel b1"));
    EXPECT_TRUE(contains(broker.log, "cancel b2"));
    EXPECT_EQ(buy(4, 1).risk_reason, RejectReason::KillSwitch);
    poll();
    EXPECT_EQ(order(1).state, State::Done);
    EXPECT_EQ(order(2).state, State::Done);
    EXPECT_FALSE(contains(broker.log, "submit fulcrum-3"));
    adapter->disengage_kill_switch(tick());
    EXPECT_EQ(buy(5, 1).status, Status::Sent);
}

TEST_F(BrokerAdapterTest, LossLimitEngagesTheKillSwitch) {
    RiskLimits l = limits();
    l.max_loss = 50 * kDollar; // $50, in tick·share units
    make(l);
    ASSERT_EQ(buy(1, 10).status, Status::Sent);
    ASSERT_EQ(sell(2, 1, k100 - 6 * kDollar).status, Status::Sent);
    ASSERT_EQ(buy(3, 1, k100 - 6 * kDollar).status, Status::Sent);
    broker.execute("fulcrum-1", 10, k100);
    poll();
    EXPECT_FALSE(adapter->state().kill_switch);
    broker.execute("fulcrum-2", 1, k100 - 6 * kDollar); // -$6 realized, 9 long marked at $94: -$60
    poll();
    EXPECT_TRUE(adapter->state().kill_switch);
    EXPECT_TRUE(contains(broker.log, "cancel b3"));
}

TEST_F(BrokerAdapterTest, UnrepresentableFillHaltsButCancelsStillGo) {
    ASSERT_EQ(buy(1, 10).status, Status::Sent);
    ASSERT_EQ(buy(2, 10).status, Status::Sent);
    broker.execute("fulcrum-1", 1, config().max_abs_price + 1); // outside the bound
    broker.execute("fulcrum-1", 1, k100);                      // after a halt: kept, not booked
    poll();
    const auto s = adapter->state();
    EXPECT_TRUE(s.halted);
    EXPECT_EQ(s.unbooked_fills.size(), 2u);
    EXPECT_EQ(s.position, 0);
    EXPECT_EQ(buy(3, 1).refusal, Refusal::Halted);
    EXPECT_TRUE(adapter->cancel(2, tick()));
    EXPECT_TRUE(contains(broker.log, "cancel b2"));
}

TEST_F(BrokerAdapterTest, PositionKeeperOverflowHalts) {
    ASSERT_EQ(buy(1, 10).status, Status::Sent);
    // A broker report no real fill could produce: the cost basis overflows.
    broker.foreign_fill("SPY", Side::Buy, std::uint64_t{1} << 62, k100);
    poll();
    EXPECT_TRUE(adapter->halted());
    EXPECT_EQ(adapter->state().position, 0);
    EXPECT_EQ(adapter->state().unbooked_fills.size(), 1u);
}

// ------------------------------------------------------------- replace

TEST_F(BrokerAdapterTest, ReplaceIsCancelThenNewWithBothReserved) {
    ASSERT_EQ(buy(1, 10, k100 - 100).status, Status::Sent);
    broker.cancel_down = true;
    ASSERT_EQ(adapter->replace(1, 2, k100 - 200, 30, tick()).status, Status::Queued);
    EXPECT_EQ(adapter->state().open_buy, 40u);
    EXPECT_EQ(count_prefix(broker.log, "submit"), 1u);
    EXPECT_EQ(buy(3, 61).risk_reason, RejectReason::PositionLimit);

    broker.cancel_down = false;
    poll(); // cancel goes out; this broker cancels at once
    poll(); // the status shows canceled: the replacement goes
    EXPECT_EQ(order(1).state, State::Done);
    EXPECT_EQ(order(2).state, State::Working);
    EXPECT_TRUE(contains(broker.log, "submit fulcrum-2 buy 30 @" + std::to_string(k100 - 200)));
    EXPECT_EQ(adapter->state().open_buy, 30u);
}

TEST_F(BrokerAdapterTest, ReplaceAfterPartialFillSendsTheRemainder) {
    ASSERT_EQ(buy(1, 10, k100 - 100).status, Status::Sent);
    broker.execute("fulcrum-1", 4, k100 - 100);
    poll();
    ASSERT_EQ(adapter->replace(1, 2, k100 - 200, 10, tick()).status, Status::Queued);
    poll();
    EXPECT_TRUE(contains(broker.log, "submit fulcrum-2 buy 6 @"));
    EXPECT_EQ(adapter->state().open_buy, 6u);
}

TEST_F(BrokerAdapterTest, FillAfterCancelRequestedIsBookedAndDropsTheReplacement) {
    ASSERT_EQ(buy(1, 10, k100 - 100).status, Status::Sent);
    broker.cancel_down = true;
    ASSERT_EQ(adapter->replace(1, 2, k100 - 200, 10, tick()).status, Status::Queued);
    broker.execute("fulcrum-1", 10, k100 - 100); // fills before the cancel lands
    broker.cancel_down = false;
    poll();
    EXPECT_EQ(adapter->positions().position(1), 10);
    EXPECT_EQ(order(1).state, State::Done);
    EXPECT_EQ(order(2).state, State::NotSent);
    EXPECT_FALSE(contains(broker.log, "submit fulcrum-2"));
}

TEST_F(BrokerAdapterTest, ReplaceOfADeadOrderIsRefused) {
    EXPECT_EQ(adapter->replace(9, 10, k100, 1, tick()).refusal, Refusal::UnknownOrder);
    ASSERT_EQ(buy(1, 1).status, Status::Sent);
    ASSERT_TRUE(adapter->cancel(1, tick()));
    EXPECT_EQ(adapter->replace(1, 2, k100, 1, tick()).refusal, Refusal::UnknownOrder);
}

// ------------------------------------------------------------- inputs

TEST_F(BrokerAdapterTest, TimeMustNotGoBackwards) {
    EXPECT_THROW(adapter->poll(t - 1), std::invalid_argument);
}

TEST_F(BrokerAdapterTest, QuoteValidation) {
    EXPECT_THROW(adapter->update_quote(k100, k100, tick()), std::invalid_argument);
    EXPECT_THROW(adapter->update_quote(0, k100, tick()), std::invalid_argument);
    EXPECT_THROW(adapter->update_quote(k100, config().max_abs_price + 1, tick()), std::invalid_argument);
}

} // namespace
} // namespace fulcrum::broker

namespace fulcrum::broker {
namespace {

// --------------------------------------------------------- review-2 fixes

TEST_F(BrokerAdapterTest, DeferredFillIsReadBeforeTheNextSubmitTakesRisk) {
    broker.submit_modes = {FakeBroker::SubmitMode::AcceptButLoseAnswer};
    ASSERT_EQ(buy(1, 1).status, Status::Ambiguous);
    broker.foreign_fill("SPY", Side::Buy, 60, k100); // someone else's order
    broker.lookup_down = true;
    poll(); // the fill waits for the unsettled submit
    EXPECT_TRUE(adapter->state().fills_behind);
    EXPECT_EQ(adapter->positions().position(1), 0);
    broker.lookup_down = false;
    // Settling order 1 is not enough: the waiting fill is read first, and
    // it engages the kill switch.
    const auto r = buy(2, 50);
    EXPECT_EQ(r.status, Status::RiskRejected);
    EXPECT_EQ(r.risk_reason, RejectReason::KillSwitch);
    EXPECT_EQ(adapter->positions().position(1), 60);
    EXPECT_FALSE(adapter->state().fills_behind);
}

TEST_F(BrokerAdapterTest, ChainedReplaceKeepsTheTotal) {
    ASSERT_EQ(buy(1, 10).status, Status::Sent);
    broker.execute("fulcrum-1", 4, k100);
    poll();
    ASSERT_EQ(adapter->replace(1, 2, k100 - 100, 10, tick()).status, Status::Queued);
    poll();
    poll();
    ASSERT_EQ(order(2).state, State::Working);
    EXPECT_EQ(order(2).quantity, 6u);
    EXPECT_EQ(order(2).prior_filled, 4u);
    // Replace the replacement to the same total: 4 filled already, so 6.
    ASSERT_EQ(adapter->replace(2, 3, k100 - 200, 10, tick()).status, Status::Queued);
    EXPECT_EQ(adapter->state().open_buy, 12u); // order 2's 6, and order 3's 6
    poll();
    poll();
    ASSERT_EQ(order(3).state, State::Working);
    EXPECT_EQ(order(3).quantity, 6u);
    EXPECT_TRUE(contains(broker.log, "submit fulcrum-3 buy 6 @"));
    EXPECT_EQ(adapter->state().open_buy, 6u);
}

TEST_F(BrokerAdapterTest, ReplacementWaitsForEachUnsettledSubmit) {
    ASSERT_EQ(buy(1, 5).status, Status::Sent);
    ASSERT_EQ(buy(2, 5).status, Status::Sent);
    broker.cancel_down = true;
    ASSERT_EQ(adapter->replace(1, 3, k100, 5, tick()).status, Status::Queued);
    ASSERT_EQ(adapter->replace(2, 4, k100, 5, tick()).status, Status::Queued);
    broker.cancel_down = false;
    broker.submit_modes = {FakeBroker::SubmitMode::AcceptButLoseAnswer};
    poll(); // cancels go out
    poll(); // both canceled: order 3 goes, its answer is lost
    EXPECT_EQ(order(3).state, State::Unknown);
    EXPECT_EQ(order(4).state, State::AwaitingOriginal);
    EXPECT_EQ(count_prefix(broker.log, "submit fulcrum-4"), 0u);
    poll(); // 3 is settled, then 4 goes
    EXPECT_EQ(order(3).state, State::Working);
    EXPECT_EQ(order(4).state, State::Working);
}

TEST_F(BrokerAdapterTest, ReplacementIsDroppedWhenTheOriginalFillsInstead) {
    ASSERT_EQ(buy(1, 10).status, Status::Sent);
    broker.cancel_down = true;
    ASSERT_EQ(adapter->replace(1, 2, k100, 20, tick()).status, Status::Queued);
    broker.execute("fulcrum-1", 10, k100); // fills before the cancel lands
    broker.cancel_down = false;
    poll();
    poll();
    EXPECT_EQ(order(1).state, State::Done);
    EXPECT_EQ(order(1).broker_status, BrokerOrderStatus::Filled);
    EXPECT_EQ(order(2).state, State::NotSent);
    EXPECT_EQ(count_prefix(broker.log, "submit fulcrum-2"), 0u);
    EXPECT_EQ(adapter->state().open_buy, 0u);
}

TEST_F(BrokerAdapterTest, WrongSideFillDoesNotReleaseTheOrder) {
    ASSERT_EQ(buy(1, 10).status, Status::Sent);
    broker.fill_on("b1", Side::Sell, 5, k100);
    broker.cancel_down = true; // so the kill switch's cancel doesn't take yet
    poll();
    EXPECT_EQ(adapter->positions().position(1), -5);
    EXPECT_EQ(order(1).booked, 0u);
    EXPECT_EQ(adapter->state().open_buy, 10u); // it can still buy 10
    ASSERT_EQ(adapter->state().unexplained_fills.size(), 1u);
    EXPECT_TRUE(adapter->state().kill_switch);
    EXPECT_FALSE(adapter->disengage_kill_switch(tick())); // not until it's looked at
    EXPECT_TRUE(adapter->state().kill_switch);
    EXPECT_FALSE(adapter->acknowledge_unexplained_fills(2, tick()));
    EXPECT_TRUE(adapter->acknowledge_unexplained_fills(1, tick()));
    EXPECT_TRUE(adapter->disengage_kill_switch(tick()));
    EXPECT_FALSE(adapter->state().kill_switch);
}

TEST_F(BrokerAdapterTest, UnreadableFillForAnotherSymbolIsSkipped) {
    broker.unreadable_fill("AAPL");
    ASSERT_EQ(buy(1, 10).status, Status::Sent);
    broker.execute("fulcrum-1", 3, k100);
    poll();
    EXPECT_EQ(adapter->positions().position(1), 3);
    EXPECT_FALSE(adapter->halted());
    EXPECT_EQ(adapter->state().fill_cursor, broker.feed.back().activity_id);
}

TEST_F(BrokerAdapterTest, UnreadableFillForThisSymbolHalts) {
    ASSERT_EQ(buy(1, 10).status, Status::Sent);
    broker.unreadable_fill("SPY");
    poll();
    EXPECT_TRUE(adapter->halted());
    ASSERT_EQ(adapter->state().unbooked_fills.size(), 1u);
    EXPECT_EQ(adapter->state().unbooked_fills[0].problem, "fractional quantity");
    EXPECT_EQ(buy(2, 1).refusal, Refusal::Halted);
}

TEST_F(BrokerAdapterTest, FeedThatRepeatsAFullPageDoesNotSpin) {
    broker.page_size = 1;
    broker.ignore_cursor = true; // always the first page
    ASSERT_EQ(buy(1, 10).status, Status::Sent);
    broker.execute("fulcrum-1", 2, k100);
    const std::size_t before = count_prefix(broker.log, "fills_after");
    poll();
    EXPECT_EQ(count_prefix(broker.log, "fills_after") - before, 2u); // the page, then the same page: stop
    EXPECT_EQ(adapter->positions().position(1), 2);
}

TEST_F(BrokerAdapterTest, RefusedCancelIsRetriedWhileTheOrderIsLive) {
    ASSERT_EQ(buy(1, 10).status, Status::Sent);
    broker.cancel_refused = true;
    EXPECT_TRUE(adapter->cancel(1, tick()));
    EXPECT_EQ(count_prefix(broker.log, "cancel b1"), 1u);
    poll(); // still New at the broker: ask again
    EXPECT_EQ(count_prefix(broker.log, "cancel b1"), 2u);
    broker.cancel_refused = false;
    poll();
    poll();
    EXPECT_EQ(order(1).state, State::Done);
}

// ------------------------------------------------------- review-3 fixes

TEST_F(BrokerAdapterTest, FillThatHaltsDuringASubmitStopsThatSubmit) {
    broker.submit_modes = {FakeBroker::SubmitMode::AcceptButLoseAnswer};
    ASSERT_EQ(buy(1, 1).status, Status::Ambiguous);
    broker.fill_on("b1", Side::Buy, 1, 200'000 * kDollar); // beyond max_abs_price
    broker.lookup_down = true;
    poll(); // the fill waits for order 1
    broker.lookup_down = false;
    EXPECT_EQ(buy(2, 10).refusal, Refusal::Halted);
    EXPECT_TRUE(adapter->halted());
    EXPECT_EQ(count_prefix(broker.log, "submit fulcrum-2"), 0u);
}

TEST_F(BrokerAdapterTest, FeedOutageBlocksNewOrders) {
    broker.foreign_fill("SPY", Side::Buy, 90, k100); // someone else's order
    broker.feed_down = true;
    poll();
    EXPECT_TRUE(adapter->state().fills_behind);
    EXPECT_EQ(buy(1, 50).refusal, Refusal::Unreconciled); // the position may be stale
    broker.feed_down = false;
    EXPECT_EQ(buy(2, 50).risk_reason, RejectReason::KillSwitch); // read first: the fill is unexplained
    EXPECT_EQ(adapter->positions().position(1), 90);
}

TEST_F(BrokerAdapterTest, QueuedReplacementWaitsForAFailedFeedRead) {
    ASSERT_EQ(buy(1, 5).status, Status::Sent);
    ASSERT_EQ(adapter->replace(1, 2, k100, 5, tick()).status, Status::Queued);
    broker.feed_down = true;
    poll();
    poll(); // the original is canceled, but fills can't be read
    EXPECT_EQ(order(1).state, State::Done);
    EXPECT_EQ(order(2).state, State::AwaitingOriginal);
    EXPECT_EQ(count_prefix(broker.log, "submit fulcrum-2"), 0u);
    broker.feed_down = false;
    poll();
    EXPECT_EQ(order(2).state, State::Working);
}

TEST_F(BrokerAdapterTest, OverfillKeepsTheOrderReserved) {
    ASSERT_EQ(buy(1, 10).status, Status::Sent);
    broker.cancel_down = true;          // so the kill switch's cancel doesn't take yet
    broker.fill_on("b1", Side::Buy, 12, k100); // more than the order was for
    poll();
    EXPECT_EQ(adapter->positions().position(1), 12);
    EXPECT_EQ(order(1).booked, 0u);
    EXPECT_EQ(adapter->state().open_buy, 10u);
    EXPECT_TRUE(adapter->state().kill_switch);
}

TEST_F(BrokerAdapterTest, LookupOfADifferentOrderSettlesNothing) {
    broker.submit_modes = {FakeBroker::SubmitMode::AcceptButLoseAnswer};
    ASSERT_EQ(buy(1, 1).status, Status::Ambiguous);
    broker.orders["fulcrum-1"].report.quantity = 100; // a colliding id: someone's 100-share order
    EXPECT_EQ(buy(2, 50).refusal, Refusal::Unreconciled);
    EXPECT_EQ(order(1).state, State::Unknown);
    EXPECT_TRUE(adapter->state().kill_switch);
    EXPECT_EQ(adapter->state().mismatched_reports, 1u);
}

TEST_F(BrokerAdapterTest, FilledReportWithoutTheFillsSettlesNothing) {
    broker.submit_modes = {FakeBroker::SubmitMode::AcceptButLoseAnswer};
    ASSERT_EQ(buy(1, 100).status, Status::Ambiguous);
    broker.orders["fulcrum-1"].report.status = BrokerOrderStatus::Filled; // but filled_qty 0
    EXPECT_EQ(buy(2, 50).refusal, Refusal::Unreconciled);
    EXPECT_EQ(order(1).state, State::Unknown);
    EXPECT_EQ(adapter->state().open_buy, 100u);
    EXPECT_TRUE(adapter->state().kill_switch);
}

TEST_F(BrokerAdapterTest, AfterAReleaseTheFeedIsReadBeforeTheNextOrder) {
    broker.submit_modes = {FakeBroker::SubmitMode::LoseRequest};
    ASSERT_EQ(buy(1, 100).status, Status::Ambiguous);
    poll();
    t += 1'000;
    // It reached the broker after all and filled; the lookup still misses.
    broker.foreign_fill("SPY", Side::Buy, 100, k100);
    ASSERT_TRUE(adapter->release_unknown(1, tick()));
    EXPECT_NE(buy(2, 100).status, Status::Sent);
    EXPECT_EQ(count_prefix(broker.log, "submit fulcrum-2"), 0u);
    EXPECT_EQ(adapter->positions().position(1), 100);
    EXPECT_TRUE(adapter->state().kill_switch);
}

TEST_F(BrokerAdapterTest, ReleaseThatFindsAMismatchSendsNothing) {
    ASSERT_EQ(buy(1, 5).status, Status::Sent); // a live order the kill switch would cancel
    broker.submit_modes = {FakeBroker::SubmitMode::AcceptButLoseAnswer};
    ASSERT_EQ(buy(2, 1).status, Status::Ambiguous);
    broker.lookup_down = true;
    t += 1'000;
    poll();
    broker.lookup_down = false;
    broker.orders["fulcrum-2"].report.filled_quantity = 3; // more than the order was for
    const std::size_t cancels = count_prefix(broker.log, "cancel");
    EXPECT_FALSE(adapter->release_unknown(2, tick()));
    EXPECT_TRUE(adapter->state().kill_switch);
    EXPECT_EQ(count_prefix(broker.log, "cancel"), cancels); // not from inside the release
    poll();
    EXPECT_GT(count_prefix(broker.log, "cancel"), cancels); // the next poll sends them
}

} // namespace
} // namespace fulcrum::broker

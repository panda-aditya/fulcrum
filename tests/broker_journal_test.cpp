#include "fulcrum/broker/broker_adapter.hpp"
#include "fulcrum/broker/journal.hpp"

#include "broker_fakes.hpp"

#include <gtest/gtest.h>

#include <sstream>

namespace fulcrum::broker {
namespace {

using testing::FakeBroker;
using Status = BrokerAdapter::SubmitOutcome::Status;
using json = nlohmann::json;

constexpr Price kDollar = 10'000;
constexpr Price k100 = 100 * kDollar;

AdapterConfig config(std::uint32_t max_orders = 1'000) {
    AdapterConfig c;
    c.symbol = "SPY";
    c.max_abs_price = 100'000 * kDollar;
    c.limits.max_order_quantity = 1'000;
    c.limits.max_order_notional = std::int64_t{1} << 50;
    c.limits.max_long = 100;
    c.limits.max_short = 100;
    c.limits.price_band_ticks = 10 * kDollar;
    c.limits.max_orders_per_window = max_orders;
    c.limits.rate_window = std::int64_t{1} << 50; // the whole test
    c.limits.max_loss = std::int64_t{1} << 40;
    c.unknown_grace = 1'000;
    return c;
}

std::vector<json> reload(const std::string& text) {
    std::istringstream in(text);
    return Journal::load(in);
}

std::size_t count_prefix(const std::vector<std::string>& log, const std::string& prefix) {
    std::size_t n = 0;
    for (const auto& s : log) n += s.rfind(prefix, 0) == 0 ? 1 : 0;
    return n;
}

// Every kind of input, an ambiguous submit, a replace, partial fills, the
// kill switch. Exactly 5 orders reach the rate check.
void run_session(BrokerAdapter& a, FakeBroker& broker, Timestamp& t) {
    ASSERT_TRUE(a.start(t += 10));
    a.update_quote(k100 - 100, k100 + 100, t += 10);
    ASSERT_EQ(a.submit(1, Side::Buy, OrderType::Limit, k100, 10, TimeInForce::GTC, t += 10).status, Status::Sent);
    broker.execute("fulcrum-1", 4, k100);
    a.poll(t += 10);
    ASSERT_EQ(a.submit(2, Side::Sell, OrderType::Limit, k100 + 100, 5, TimeInForce::GTC, t += 10).status,
              Status::Sent);
    broker.submit_modes = {FakeBroker::SubmitMode::AcceptButLoseAnswer};
    ASSERT_EQ(a.submit(3, Side::Buy, OrderType::Limit, k100 - 100, 5, TimeInForce::IOC, t += 10).status,
              Status::Ambiguous);
    a.poll(t += 10);
    ASSERT_EQ(a.replace(1, 4, k100 - 200, 10, t += 10).status, Status::Queued);
    a.poll(t += 10);
    a.poll(t += 10);
    broker.execute("fulcrum-4", 2, k100 - 200, /*publish=*/false);
    a.poll(t += 10);
    broker.publish_pending();
    a.poll(t += 10);
    a.engage_kill_switch(t += 10);
    a.poll(t += 10);
    a.disengage_kill_switch(t += 10);
    ASSERT_EQ(a.submit(5, Side::Buy, OrderType::Limit, k100 - 300, 3, TimeInForce::GTC, t += 10).status,
              Status::Sent);
    EXPECT_FALSE(a.cancel(99, t += 10)); // unknown: still journalled and replayed
}

TEST(BrokerJournal, ReplayRebuildsTheSameStateJournalAndNextDecisions) {
    FakeBroker broker;
    std::ostringstream text;
    Journal journal(&text);
    BrokerAdapter original(config(5), broker, &journal);
    Timestamp t = 1'000;
    run_session(original, broker, t);

    const std::vector<json> entries = reload(text.str());
    ASSERT_EQ(entries, journal.entries()); // the file says exactly what was kept

    FakeBroker twin = broker; // the broker as the replayed adapter will find it
    broker.log.clear();
    twin.log.clear();
    ReplayGateway gateway(entries, &twin);
    Journal rewritten;
    BrokerAdapter replayed(config(5), gateway, &rewritten);
    replay_inputs(entries, replayed, gateway);
    gateway.go_live(); // carry on against the broker from here

    EXPECT_EQ(replayed.state(), original.state());
    EXPECT_EQ(rewritten.entries(), entries);
    EXPECT_TRUE(twin.log.empty()); // replay answered everything from the journal

    // The rate window is inside RiskEngine; the next decision shows it.
    const auto a = original.submit(6, Side::Buy, OrderType::Limit, k100, 1, TimeInForce::GTC, t += 10);
    const auto b = replayed.submit(6, Side::Buy, OrderType::Limit, k100, 1, TimeInForce::GTC, t);
    EXPECT_EQ(a, b);
    EXPECT_EQ(a.risk_reason, RejectReason::RateLimited);

    // And the gateway commands each makes from here are the same.
    broker.execute("fulcrum-5", 1, k100 - 300);
    twin.execute("fulcrum-5", 1, k100 - 300);
    EXPECT_TRUE(original.cancel(5, t += 10));
    EXPECT_TRUE(replayed.cancel(5, t));
    original.poll(t += 10);
    replayed.poll(t);
    EXPECT_EQ(broker.log, twin.log);
    EXPECT_FALSE(broker.log.empty());
    EXPECT_EQ(replayed.state(), original.state());
}

TEST(BrokerJournal, CrashBetweenSubmitAndAnswerKeepsTheOrderReserved) {
    FakeBroker broker;
    Journal journal;
    BrokerAdapter live(config(), broker, &journal);
    Timestamp t = 1'000;
    ASSERT_TRUE(live.start(t += 10));
    live.update_quote(k100 - 100, k100 + 100, t += 10);
    ASSERT_EQ(live.submit(1, Side::Buy, OrderType::Limit, k100, 100, TimeInForce::GTC, t += 10).status, Status::Sent);

    // The process died after the request went out: the journal ends with
    // the submit call and no answer. The broker has the order.
    std::vector<json> cut;
    for (const json& e : journal.entries()) {
        cut.push_back(e);
        if (e.at("kind") == "call" && e.at("op") == "submit") break;
    }
    ASSERT_EQ(cut.back().at("op"), "submit");

    ReplayGateway gateway(cut, &broker);
    Journal resumed;
    BrokerAdapter restored(config(), gateway, &resumed);
    restore(cut, restored, gateway);
    EXPECT_EQ(restored.find(1)->state, BrokerAdapter::OrderState::Unknown);
    EXPECT_EQ(restored.state().open_buy, 100u);
    EXPECT_FALSE(restored.started());

    ASSERT_TRUE(restored.reconcile(t += 10)) << restored.start_failure();
    EXPECT_EQ(restored.find(1)->state, BrokerAdapter::OrderState::Working);
    EXPECT_EQ(restored.find(1)->broker_order_id, "b1");
    EXPECT_EQ(restored.submit(2, Side::Buy, OrderType::Limit, k100, 1, TimeInForce::GTC, t += 10).risk_reason,
              RejectReason::PositionLimit);
    EXPECT_EQ(count_prefix(broker.log, "submit fulcrum-1"), 1u); // never sent twice
    // The resumed journal records the cut-off call as ambiguous.
    bool ambiguous_recorded = false;
    for (const json& e : resumed.entries()) {
        if (e.at("kind") == "result" && e.at("op") == "submit") {
            ambiguous_recorded = e.at("response").at("outcome") == "ambiguous";
        }
    }
    EXPECT_TRUE(ambiguous_recorded);
}

TEST(BrokerJournal, RestartResumesFromTheFillCursorAcrossPages) {
    FakeBroker broker;
    broker.page_size = 2;
    Journal journal;
    BrokerAdapter live(config(), broker, &journal);
    Timestamp t = 1'000;
    ASSERT_TRUE(live.start(t += 10));
    live.update_quote(k100 - 100, k100 + 100, t += 10);
    ASSERT_EQ(live.submit(1, Side::Buy, OrderType::Limit, k100, 10, TimeInForce::GTC, t += 10).status, Status::Sent);
    broker.execute("fulcrum-1", 2, k100);
    broker.execute("fulcrum-1", 1, k100 - 100);
    broker.execute("fulcrum-1", 1, k100 - 200);
    live.poll(t += 10);
    const std::string cursor = live.state().fill_cursor;
    ASSERT_EQ(live.positions().position(1), 4);

    // Down for a while; more fills, two of them at a page boundary.
    broker.execute("fulcrum-1", 3, k100);
    broker.execute("fulcrum-1", 3, k100);

    broker.log.clear();
    ReplayGateway gateway(journal.entries(), &broker);
    BrokerAdapter restored(config(), gateway);
    restore(journal.entries(), restored, gateway);
    EXPECT_EQ(restored.positions().position(1), 4);
    ASSERT_TRUE(restored.reconcile(t += 10)) << restored.start_failure();
    EXPECT_EQ(restored.positions().position(1), 10);
    EXPECT_EQ(restored.state().fills_applied, 5u);
    ASSERT_FALSE(broker.log.empty());
    EXPECT_EQ(broker.log.front(), "fills_after " + cursor); // nothing re-read from before the crash
}

TEST(BrokerJournal, ReconcileRefusesWhenTheBrokerDisagrees) {
    FakeBroker broker;
    Journal journal;
    BrokerAdapter live(config(), broker, &journal);
    Timestamp t = 1'000;
    ASSERT_TRUE(live.start(t += 10));
    live.update_quote(k100 - 100, k100 + 100, t += 10);
    ASSERT_EQ(live.submit(1, Side::Buy, OrderType::Limit, k100, 10, TimeInForce::GTC, t += 10).status, Status::Sent);

    broker.extra_position = 7; // someone traded the symbol outside the adapter
    ReplayGateway gateway(journal.entries(), &broker);
    BrokerAdapter restored(config(), gateway);
    restore(journal.entries(), restored, gateway);
    EXPECT_FALSE(restored.reconcile(t += 10));
    EXPECT_NE(restored.start_failure().find("position 7"), std::string::npos);
    EXPECT_EQ(restored.submit(2, Side::Buy, OrderType::Limit, k100, 1, TimeInForce::GTC, t += 10).refusal,
              Refusal::NotStarted);
}

TEST(BrokerJournal, TamperedJournalIsDetected) {
    FakeBroker broker;
    Journal journal;
    BrokerAdapter live(config(), broker, &journal);
    Timestamp t = 1'000;
    ASSERT_TRUE(live.start(t += 10));
    live.update_quote(k100 - 100, k100 + 100, t += 10);
    ASSERT_EQ(live.submit(1, Side::Buy, OrderType::Limit, k100, 10, TimeInForce::GTC, t += 10).status, Status::Sent);

    std::vector<json> entries = journal.entries();
    for (json& e : entries) {
        if (e.at("kind") == "input" && e.at("op") == "submit") e["price"] = k100 - 100; // not what was sent
    }
    ReplayGateway gateway(entries);
    BrokerAdapter replayed(config(), gateway);
    EXPECT_THROW(replay_inputs(entries, replayed, gateway), ReplayMismatch);

    // Dropping an input leaves recorded calls unused.
    std::vector<json> missing;
    for (const json& e : journal.entries()) {
        if (!(e.at("kind") == "input" && e.at("op") == "submit")) missing.push_back(e);
    }
    ReplayGateway gateway2(missing);
    BrokerAdapter replayed2(config(), gateway2);
    EXPECT_THROW(replay_inputs(missing, replayed2, gateway2), ReplayMismatch);
}

TEST(BrokerJournal, LoadRejectsBadLines) {
    EXPECT_THROW(reload("{\"seq\":1,\"kind\":\"input\"}\n"), std::invalid_argument);
    EXPECT_THROW(reload("{\"seq\":0,\"kind\":\"input\"}\nnot json\n"), std::invalid_argument);
    EXPECT_EQ(reload("{\"seq\":0,\"kind\":\"input\"}\r\n\n").size(), 1u);
}

TEST(BrokerJournal, PricesAreIntegers) {
    FakeBroker broker;
    std::ostringstream text;
    Journal journal(&text);
    BrokerAdapter a(config(), broker, &journal);
    ASSERT_TRUE(a.start(1));
    a.update_quote(k100 - 100, k100 + 100, 2);
    EXPECT_NE(text.str().find("\"bid\":999900"), std::string::npos);
    EXPECT_EQ(text.str().find('.'), std::string::npos); // no decimal point anywhere
}

// ------------------------------------------------------- review-2 fixes

// A crash can cut the journal after any entry. Restoring from any prefix
// must not send anything to the broker before reconcile().
TEST(BrokerJournal, RestoreFromAnyCutSendsNothingBeforeReconcile) {
    FakeBroker broker;
    Journal journal;
    BrokerAdapter live(config(), broker, &journal);
    Timestamp t = 1'000;
    ASSERT_TRUE(live.start(t += 10));
    live.update_quote(k100 - 100, k100 + 100, t += 10);
    ASSERT_EQ(live.submit(1, Side::Buy, OrderType::Limit, k100, 10, TimeInForce::GTC, t += 10).status, Status::Sent);
    broker.execute("fulcrum-1", 4, k100);
    live.poll(t += 10);
    ASSERT_EQ(live.replace(1, 2, k100 - 100, 10, t += 10).status, Status::Queued);
    live.poll(t += 10); // the original is canceled
    live.poll(t += 10); // the replacement goes out
    ASSERT_EQ(live.find(2)->state, BrokerAdapter::OrderState::Working);
    ASSERT_EQ(live.submit(3, Side::Buy, OrderType::Limit, k100, 1, TimeInForce::GTC, t += 10).status, Status::Sent);

    const auto& all = journal.entries();
    for (std::size_t cut = 1; cut <= all.size(); ++cut) {
        const std::vector<json> prefix(all.begin(), all.begin() + static_cast<std::ptrdiff_t>(cut));
        FakeBroker after = broker;
        after.log.clear();
        ReplayGateway gateway(prefix, &after);
        Journal resumed;
        BrokerAdapter restored(config(), gateway, &resumed);
        restore(prefix, restored, gateway);
        EXPECT_TRUE(after.log.empty()) << "cut " << cut << ": " << after.log.front();
        EXPECT_FALSE(restored.started());
        // And what it holds is never less than what the live adapter had
        // reserved at that point (here: never negative, never released).
        for (const auto& o : restored.state().orders) {
            if (o.state == BrokerAdapter::OrderState::Unknown) {
                EXPECT_GT(o.quantity, 0u);
            }
        }
        restored.reconcile(t + 10'000); // may or may not succeed; must not throw
    }
}

TEST(BrokerJournal, ReconcileComparesTheOpenOrdersThemselves) {
    FakeBroker broker;
    Journal journal;
    BrokerAdapter live(config(), broker, &journal);
    Timestamp t = 1'000;
    ASSERT_TRUE(live.start(t += 10));
    live.update_quote(k100 - 100, k100 + 100, t += 10);
    ASSERT_EQ(live.submit(1, Side::Buy, OrderType::Limit, k100, 1, TimeInForce::GTC, t += 10).status, Status::Sent);

    // While down: order 1 is canceled and someone opens a 100-share buy.
    broker.set_status("fulcrum-1", BrokerOrderStatus::Canceled);
    broker.extra_open_orders = 1;

    ReplayGateway gateway(journal.entries(), &broker);
    BrokerAdapter restored(config(), gateway);
    restore(journal.entries(), restored, gateway);
    broker.lookup_down = true; // order 1's status can't be read
    EXPECT_FALSE(restored.reconcile(t += 10));
    EXPECT_NE(restored.start_failure().find("could not all be read"), std::string::npos);
    broker.lookup_down = false;
    EXPECT_FALSE(restored.reconcile(t += 10)); // one open order each, but not the same one
    EXPECT_NE(restored.start_failure().find("open orders"), std::string::npos);
    broker.extra_open_orders = 0;
    EXPECT_TRUE(restored.reconcile(t += 10)) << restored.start_failure();
}

TEST(BrokerJournal, ReconcileMatchesOpenOrdersOneForOne) {
    FakeBroker broker;
    Journal journal;
    BrokerAdapter live(config(), broker, &journal);
    Timestamp t = 1'000;
    ASSERT_TRUE(live.start(t += 10));
    live.update_quote(k100 - 100, k100 + 100, t += 10);
    ASSERT_EQ(live.submit(1, Side::Buy, OrderType::Limit, k100, 1, TimeInForce::GTC, t += 10).status, Status::Sent);

    // Same count, different order: the broker lists someone else's
    // 100-share buy, not order 1.
    broker.hidden_open_order = "fulcrum-1";
    broker.extra_open_orders = 1;
    ReplayGateway gateway(journal.entries(), &broker);
    BrokerAdapter restored(config(), gateway);
    restore(journal.entries(), restored, gateway);
    EXPECT_FALSE(restored.reconcile(t += 10));
    EXPECT_NE(restored.start_failure().find("fulcrum-1 is not open"), std::string::npos) << restored.start_failure();
    broker.hidden_open_order.clear();
    broker.extra_open_orders = 0;
    EXPECT_TRUE(restored.reconcile(t += 10)) << restored.start_failure();
}

TEST(BrokerJournal, ReconcileRefusesWhileFillsArriveDuringIt) {
    FakeBroker broker;
    Journal journal;
    BrokerAdapter live(config(), broker, &journal);
    Timestamp t = 1'000;
    ASSERT_TRUE(live.start(t += 10));
    live.update_quote(k100 - 100, k100 + 100, t += 10);
    ASSERT_EQ(live.submit(1, Side::Buy, OrderType::Limit, k100, 5, TimeInForce::GTC, t += 10).status, Status::Sent);

    ReplayGateway gateway(journal.entries(), &broker);
    BrokerAdapter restored(config(), gateway);
    restore(journal.entries(), restored, gateway);
    // An AAPL fill lands after the feed was read: the position still
    // matches, but the adapter is behind the broker's newest fill.
    broker.before_baseline = [&] { broker.foreign_fill("AAPL", Side::Buy, 1, k100); };
    EXPECT_FALSE(restored.reconcile(t += 10));
    EXPECT_NE(restored.start_failure().find("not read yet"), std::string::npos) << restored.start_failure();
    EXPECT_TRUE(restored.reconcile(t += 10)) << restored.start_failure();
    EXPECT_EQ(restored.state().fill_cursor, broker.feed.back().activity_id);
}

TEST(BrokerJournal, ReconcileWaitsForTheFeedToCatchUp) {
    FakeBroker broker;
    Journal journal;
    BrokerAdapter live(config(), broker, &journal);
    Timestamp t = 1'000;
    ASSERT_TRUE(live.start(t += 10));
    live.update_quote(k100 - 100, k100 + 100, t += 10);
    ASSERT_EQ(live.submit(1, Side::Buy, OrderType::Limit, k100, 5, TimeInForce::GTC, t += 10).status, Status::Sent);
    broker.execute("fulcrum-1", 5, k100);

    ReplayGateway gateway(journal.entries(), &broker);
    BrokerAdapter restored(config(), gateway);
    restore(journal.entries(), restored, gateway);
    broker.feed_down = true; // the status says filled; the fill can't be read
    EXPECT_FALSE(restored.reconcile(t += 10));
    broker.feed_down = false;
    EXPECT_TRUE(restored.reconcile(t += 10)) << restored.start_failure();
    EXPECT_EQ(restored.positions().position(1), 5);
}

TEST(BrokerJournal, FailedJournalWriteStopsTheOrder) {
    FakeBroker broker;
    std::ostringstream text;
    Journal journal(&text);
    BrokerAdapter a(config(), broker, &journal);
    Timestamp t = 1'000;
    ASSERT_TRUE(a.start(t += 10));
    a.update_quote(k100 - 100, k100 + 100, t += 10);
    text.setstate(std::ios::badbit); // the disk is full
    EXPECT_THROW(a.submit(1, Side::Buy, OrderType::Limit, k100, 10, TimeInForce::GTC, t += 10), JournalError);
    EXPECT_EQ(count_prefix(broker.log, "submit"), 0u);
    EXPECT_TRUE(a.halted());
    EXPECT_THROW(a.poll(t += 10), JournalError); // and stays failed
}

TEST(BrokerJournal, ReplayUnderOtherLimitsIsRefused) {
    FakeBroker broker;
    Journal journal;
    BrokerAdapter live(config(1), broker, &journal);
    ASSERT_TRUE(live.start(10));
    ASSERT_EQ(journal.entries().front().at("kind"), "config");

    ReplayGateway gateway(journal.entries());
    BrokerAdapter other(config(10), gateway);
    EXPECT_THROW(replay_inputs(journal.entries(), other, gateway), ReplayMismatch);
}

// ------------------------------------------------------- review-3 fixes

TEST(BrokerJournal, TornLastWriteIsLeftOutAndTheSubmitStaysReserved) {
    FakeBroker broker;
    std::ostringstream text;
    Journal journal(&text);
    BrokerAdapter live(config(), broker, &journal);
    Timestamp t = 1'000;
    ASSERT_TRUE(live.start(t += 10));
    live.update_quote(k100 - 100, k100 + 100, t += 10);
    ASSERT_EQ(live.submit(1, Side::Buy, OrderType::Limit, k100, 100, TimeInForce::GTC, t += 10).status, Status::Sent);

    // The process died half-way through writing the submit's answer.
    std::string file = text.str();
    const std::size_t last = file.rfind('\n', file.size() - 2);
    file = file.substr(0, last + 1) + file.substr(last + 1, 20);
    bool torn = false;
    std::istringstream in(file);
    const auto entries = Journal::load(in, &torn);
    EXPECT_TRUE(torn);
    ASSERT_EQ(entries.back().at("kind"), "call");
    ASSERT_EQ(entries.back().at("op"), "submit");

    ReplayGateway gateway(entries, &broker);
    BrokerAdapter restored(config(), gateway);
    restore(entries, restored, gateway);
    EXPECT_EQ(restored.find(1)->state, BrokerAdapter::OrderState::Unknown);
    EXPECT_EQ(restored.state().open_buy, 100u);

    // Damage anywhere else is still an error.
    std::istringstream bad("{\"seq\":0,\"kind\":\"config\"}\n{\"seq\":1,\"ki\n{\"seq\":2}\n");
    EXPECT_THROW(Journal::load(bad), std::invalid_argument);
}

TEST(BrokerJournal, StartIsRefusedAfterARestore) {
    FakeBroker broker;
    Journal journal;
    BrokerAdapter live(config(), broker, &journal);
    Timestamp t = 1'000;
    ASSERT_TRUE(live.start(t += 10)); // no orders, empty cursor

    // While down, someone buys and sells: flat again, but fills to book.
    broker.foreign_fill("SPY", Side::Buy, 5, k100);
    broker.foreign_fill("SPY", Side::Sell, 5, k100 + 100);
    ReplayGateway gateway(journal.entries(), &broker);
    BrokerAdapter restored(config(), gateway);
    restore(journal.entries(), restored, gateway);
    EXPECT_FALSE(restored.start(t += 10));
    EXPECT_NE(restored.start_failure().find("reconcile"), std::string::npos);
    restored.reconcile(t += 10);
    EXPECT_EQ(restored.state().fills_applied, 2u); // the fills were read, not skipped
}

TEST(BrokerJournal, NothingIsSentBeforeReconcileSucceeds) {
    FakeBroker broker;
    Journal journal;
    BrokerAdapter live(config(), broker, &journal);
    Timestamp t = 1'000;
    ASSERT_TRUE(live.start(t += 10));
    live.update_quote(k100 - 100, k100 + 100, t += 10);
    ASSERT_EQ(live.submit(1, Side::Buy, OrderType::Limit, k100, 5, TimeInForce::GTC, t += 10).status, Status::Sent);
    broker.cancel_down = true;
    ASSERT_TRUE(live.cancel(1, t += 10)); // wanted, not yet sent
    broker.cancel_down = false;

    broker.extra_position = 7; // the broker disagrees
    broker.log.clear();
    ReplayGateway gateway(journal.entries(), &broker);
    BrokerAdapter restored(config(), gateway);
    restore(journal.entries(), restored, gateway);
    EXPECT_FALSE(restored.reconcile(t += 10));
    EXPECT_EQ(count_prefix(broker.log, "cancel"), 0u);
    broker.extra_position = 0;
    EXPECT_TRUE(restored.reconcile(t += 10)) << restored.start_failure();
    EXPECT_EQ(count_prefix(broker.log, "cancel"), 1u); // now it goes
}

TEST(BrokerJournal, ReconcileComparesBrokerOrderIds) {
    FakeBroker broker;
    Journal journal;
    BrokerAdapter live(config(), broker, &journal);
    Timestamp t = 1'000;
    ASSERT_TRUE(live.start(t += 10));
    live.update_quote(k100 - 100, k100 + 100, t += 10);
    ASSERT_EQ(live.submit(1, Side::Buy, OrderType::Limit, k100, 5, TimeInForce::GTC, t += 10).status, Status::Sent);

    broker.baseline_id_suffix = "-other"; // same client id and size, another broker order
    ReplayGateway gateway(journal.entries(), &broker);
    BrokerAdapter restored(config(), gateway);
    restore(journal.entries(), restored, gateway);
    EXPECT_FALSE(restored.reconcile(t += 10));
    broker.baseline_id_suffix.clear();
    EXPECT_TRUE(restored.reconcile(t += 10)) << restored.start_failure();
}

TEST(BrokerJournal, RecoveryNeverPostsAndReleaseIsReplayed) {
    FakeBroker broker;
    Journal journal;
    BrokerAdapter live(config(), broker, &journal);
    Timestamp t = 1'000;
    ASSERT_TRUE(live.start(t += 10));
    live.update_quote(k100 - 100, k100 + 100, t += 10);
    broker.submit_modes = {FakeBroker::SubmitMode::LoseRequest};
    ASSERT_EQ(live.submit(1, Side::Buy, OrderType::Limit, k100, 100, TimeInForce::GTC, t += 10).status,
              Status::Ambiguous);

    broker.log.clear();
    t += 10'000; // well past the grace period
    ReplayGateway gateway(journal.entries(), &broker);
    Journal resumed;
    BrokerAdapter restored(config(), gateway, &resumed);
    restore(journal.entries(), restored, gateway);
    EXPECT_FALSE(restored.reconcile(t += 10)); // the lost submit is still unsettled
    EXPECT_EQ(count_prefix(broker.log, "submit"), 0u);
    EXPECT_EQ(restored.find(1)->state, BrokerAdapter::OrderState::Unknown);

    EXPECT_TRUE(restored.release_unknown(1, t += 10));
    EXPECT_TRUE(restored.reconcile(t += 10)) << restored.start_failure();
    EXPECT_EQ(count_prefix(broker.log, "submit"), 0u);

    // The release is an input: a second restore reproduces it.
    ReplayGateway again(resumed.entries(), &broker);
    BrokerAdapter twice(config(), again);
    restore(resumed.entries(), twice, again);
    EXPECT_EQ(twice.find(1)->state, BrokerAdapter::OrderState::Rejected);
    EXPECT_EQ(twice.state().released_unknowns, 1u);
}

TEST(BrokerJournal, JournalOfAnotherVersionIsRefused) {
    FakeBroker broker;
    Journal journal;
    BrokerAdapter live(config(), broker, &journal);
    ASSERT_TRUE(live.start(1'000));
    std::vector<nlohmann::json> entries = journal.entries();
    entries.at(0).at("config")["version"] = 2; // the previous format
    ReplayGateway gateway(entries, &broker);
    BrokerAdapter restored(config(), gateway);
    try {
        restore(entries, restored, gateway);
        FAIL() << "a version-2 journal was replayed";
    } catch (const ReplayMismatch& e) {
        EXPECT_NE(std::string(e.what()).find("version 2"), std::string::npos) << e.what();
    }
}

} // namespace
} // namespace fulcrum::broker

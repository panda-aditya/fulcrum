#include "fulcrum/order_generator.hpp"
#include "fulcrum/venue.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <map>
#include <random>

using namespace fulcrum;

namespace {

constexpr AccountId kAccounts = 8;
constexpr int kEvents = 20000;

// Limits differ per account so every kind of rejection actually happens:
// tight loss limits on 1 and 2 (they get killed), a slow rate limit on 3,
// a small order-size cap on 8, and position limits that vary.
RiskLimits limits_for(AccountId account) {
    RiskLimits l;
    l.max_order_quantity = (account == 8) ? 30 : 80;
    l.max_order_notional = 10'100 * 70;
    l.max_long = 100 + 25 * static_cast<std::int64_t>(account);
    l.max_short = 100 + 20 * static_cast<std::int64_t>(account);
    l.price_band_ticks = 60;
    l.max_orders_per_window = (account == 3) ? 1 : 1000;
    l.rate_window = 20'000'000; // 20 ms of simulated time
    l.max_loss = (account <= 2) ? 2'000 : 1'000'000'000;
    return l;
}

struct Coverage {
    std::size_t trades = 0;
    std::size_t owner_cancels = 0;
    std::size_t stale_cancels = 0;
    std::size_t wrong_owner_cancels = 0;
    std::size_t replaces = 0;
    std::size_t self_trade_cancels = 0;
    std::size_t kills = 0;
    std::map<RejectReason, std::size_t> rejects;
};

struct SessionOutcome {
    std::uint64_t hash = 14695981039346656037ULL; // FNV-1a over every result
    std::map<AccountId, std::int64_t> positions;
    std::map<AccountId, std::int64_t> realized;
    Coverage coverage;
};

void mix(std::uint64_t& h, std::uint64_t v) {
    for (int i = 0; i < 8; ++i) {
        h ^= (v >> (8 * i)) & 0xff;
        h *= 1099511628211ULL;
    }
}

void mix_result(std::uint64_t& h, const Venue::Result& r) {
    mix(h, static_cast<std::uint64_t>(r.status));
    mix(h, r.reject_reason ? static_cast<std::uint64_t>(*r.reject_reason) + 1 : 0);
    mix(h, r.trades.size());
    for (const Trade& t : r.trades) {
        mix(h, t.seq);
        mix(h, t.buy_order_id);
        mix(h, t.sell_order_id);
        mix(h, t.buy_account);
        mix(h, t.sell_account);
        mix(h, t.aggressor_order_id);
        mix(h, static_cast<std::uint64_t>(t.price));
        mix(h, t.quantity);
    }
    mix(h, r.resting_quantity);
    for (const auto& c : r.self_trade_cancelled) {
        mix(h, c.order_id);
        mix(h, c.quantity);
    }
    mix(h, r.aggressor_cancelled_quantity);
    for (AccountId a : r.killed_accounts) mix(h, a);
    for (OrderId id : r.kill_cancelled) mix(h, id);
}

// Drives one venue through a seeded session. When `check` is set, every
// invariant is asserted after every message (via gtest ASSERTs, so a
// failure stops the session).
void run_session(std::uint64_t seed, bool check, SessionOutcome& out) {
    VenueConfig config;
    config.reference_seed = 10'000;
    config.max_abs_price = 1'000'000;
    Venue venue("STRESS", config);
    for (AccountId a = 1; a <= kAccounts; ++a) venue.register_account(a, limits_for(a));

    OrderGenerator::Config gen_config;
    gen_config.random_seed = seed;
    gen_config.price_band = 40;
    gen_config.max_quantity = 60;
    gen_config.account_count = kAccounts;
    OrderGenerator generator(gen_config);
    std::mt19937_64 rng(seed ^ 0xA5A5A5A5ULL);

    std::map<AccountId, std::int64_t> cash; // tracked independently of PositionKeeper
    OrderId stale_id = 1'000'000'000;
    Coverage& cov = out.coverage;

    auto absorb = [&](const Venue::Result& r) {
        mix_result(out.hash, r);
        if (r.reject_reason) ++cov.rejects[*r.reject_reason];
        cov.self_trade_cancels += r.self_trade_cancelled.size();
        cov.kills += r.killed_accounts.size();
        for (const Trade& t : r.trades) {
            ++cov.trades;
            const auto q = static_cast<std::int64_t>(t.quantity);
            cash[t.buy_account] -= q * t.price;
            cash[t.sell_account] += q * t.price;
        }
    };

    for (int i = 0; i < kEvents; ++i) {
        const auto event = generator.next();
        const Timestamp now = event.timestamp_ns;

        // A few scheduled manual switches.
        if (i == 5'000) venue.engage_kill_switch(5);
        if (i == 9'000) venue.disengage_kill_switch(5);
        if (i == 15'000) venue.engage_global_kill_switch();
        if (i == 15'100) venue.disengage_global_kill_switch();

        if (event.type == OrderGenerator::EventType::Add) {
            const auto roll = rng() % 10;
            Venue::NewOrder order{event.order_id, event.account, event.side, OrderType::Limit,
                                  event.price, event.quantity, TimeInForce::GTC};
            if (roll == 0) {
                order.type = OrderType::Market;
                order.time_in_force = TimeInForce::IOC;
            } else if (roll == 1) {
                order.time_in_force = TimeInForce::IOC;
            } else if (roll == 2) {
                order.time_in_force = TimeInForce::FOK;
            }
            absorb(venue.submit(order, now));
        } else {
            // The generator's live list doesn't know about fills, rejects
            // or kills, so ordinary cancels pick from what's really resting.
            const auto resting = venue.book().resting_orders();
            if (!resting.empty()) {
                const Order& target = resting[rng() % resting.size()];
                auto r = venue.cancel(target.id, target.account, now);
                if (check) ASSERT_EQ(r.status, Venue::Status::Accepted);
                ++cov.owner_cancels;
                absorb(r);
            }
        }

        // Injected edge cases.
        if (i % 97 == 0) {
            auto r = venue.cancel(stale_id++, 1, now);
            if (check) ASSERT_EQ(r.status, Venue::Status::UnknownOrder);
            ++cov.stale_cancels;
            absorb(r);
        }
        if (i % 101 == 0) {
            const auto resting = venue.book().resting_orders();
            if (!resting.empty()) {
                const Order& target = resting[rng() % resting.size()];
                const AccountId wrong = target.account % kAccounts + 1;
                auto r = venue.cancel(target.id, wrong, now);
                if (check) {
                    ASSERT_EQ(r.status, Venue::Status::NotOwner);
                    ASSERT_TRUE(venue.book().contains(target.id));
                }
                ++cov.wrong_owner_cancels;
                absorb(r);
            }
        }
        if (i % 53 == 0) {
            const auto resting = venue.book().resting_orders();
            if (!resting.empty()) {
                const Order target = resting[rng() % resting.size()];
                const Price new_price = target.price + static_cast<Price>(rng() % 9) - 4;
                const Quantity new_qty = 1 + rng() % 60;
                auto r = venue.replace(target.id, target.account, new_price, new_qty, now);
                if (check && r.status == Venue::Status::Rejected) {
                    ASSERT_TRUE(venue.book().contains(target.id));
                    ASSERT_EQ(venue.book().get_order(target.id).price, target.price);
                    ASSERT_EQ(venue.book().get_order(target.id).quantity, target.quantity);
                }
                ++cov.replaces;
                absorb(r);
            }
        }

        if (!check) continue;

        // --- invariants, after every event ---
        ASSERT_FALSE(venue.is_halted());
        const auto resting = venue.book().resting_orders();
        std::map<AccountId, Quantity> open_buy, open_sell;
        for (const Order& o : resting) (o.side == Side::Buy ? open_buy : open_sell)[o.account] += o.quantity;

        std::int64_t net = 0;
        for (AccountId a = 1; a <= kAccounts; ++a) {
            const RiskLimits l = limits_for(a);
            const std::int64_t pos = venue.positions().position(a);
            net += pos;

            // Book counters match a brute-force sum.
            ASSERT_EQ(venue.book().open_quantity(a, Side::Buy), open_buy[a]) << "event " << i;
            ASSERT_EQ(venue.book().open_quantity(a, Side::Sell), open_sell[a]) << "event " << i;

            // Worst-case exposure never exceeds the limits.
            ASSERT_LE(pos + static_cast<std::int64_t>(open_buy[a]), l.max_long) << "account " << a << " event " << i;
            ASSERT_GE(pos - static_cast<std::int64_t>(open_sell[a]), -l.max_short) << "account " << a << " event " << i;

            // A killed account has nothing resting.
            if (venue.kill_switch_engaged(a)) {
                ASSERT_EQ(open_buy[a] + open_sell[a], 0u) << "killed account " << a << " still resting";
            }

            if (auto mark = venue.last_trade_price()) {
                // Exact P&L against independently tracked cash.
                ASSERT_EQ(venue.positions().total_pnl(a, *mark), cash[a] + pos * *mark) << "event " << i;
                // Every account was revalued: none sits past its loss
                // limit without its switch engaged.
                if (!venue.kill_switch_engaged(a)) {
                    ASSERT_GT(venue.positions().total_pnl(a, *mark), -l.max_loss) << "account " << a << " event " << i;
                }
            }
        }
        ASSERT_EQ(net, 0) << "positions don't net to zero at event " << i;
    }

    for (AccountId a = 1; a <= kAccounts; ++a) {
        out.positions[a] = venue.positions().position(a);
        out.realized[a] = venue.positions().realized_pnl(a);
    }
}

} // namespace

TEST(VenueStressTest, MultiAccountSession_InvariantsHoldAfterEveryEvent) {
    SessionOutcome out;
    run_session(77, /*check=*/true, out);
    if (HasFatalFailure()) return;

    // The run must actually exercise what it claims to test.
    const Coverage& c = out.coverage;
    EXPECT_GT(c.trades, 1000u);
    EXPECT_GT(c.owner_cancels, 100u);
    EXPECT_GT(c.stale_cancels, 0u);
    EXPECT_GT(c.wrong_owner_cancels, 0u);
    EXPECT_GT(c.replaces, 0u);
    EXPECT_GT(c.self_trade_cancels, 0u);
    EXPECT_GT(c.kills, 0u);
    for (RejectReason reason : {RejectReason::KillSwitch, RejectReason::RateLimited, RejectReason::OrderQuantity,
                                RejectReason::PositionLimit}) {
        EXPECT_GT(c.rejects.count(reason) ? c.rejects.at(reason) : 0u, 0u) << "never saw " << to_string(reason);
    }
}

TEST(VenueStressTest, Determinism_SameSeedSameEventLog_DifferentSeedDifferent) {
    SessionOutcome a, b, other;
    run_session(2026, /*check=*/false, a);
    run_session(2026, /*check=*/false, b);
    run_session(2027, /*check=*/false, other);

    EXPECT_EQ(a.hash, b.hash);
    EXPECT_EQ(a.positions, b.positions);
    EXPECT_EQ(a.realized, b.realized);
    EXPECT_NE(a.hash, other.hash);
}

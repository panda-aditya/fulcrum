#include "fulcrum/matching_engine.hpp"
#include "fulcrum/order_generator.hpp"

#include "golden.hpp"
#include "replay_hash.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <random>

using namespace fulcrum;

namespace {

constexpr AccountId kAccounts = 8;
constexpr int kEvents = 50'000;

struct EngineSessionOutcome {
    replay::ReplayHash hash;
    std::size_t trades = 0;
    std::size_t self_trade_cancels = 0;
    std::size_t fok_rejects = 0;
    std::size_t cancels = 0;
    std::size_t stale_cancels = 0;
    std::size_t replaces = 0;
};

// Seeded flow straight through the matching engine, with no risk checks:
// GTC limits, plus some IOC, FOK and market orders, cancels and replaces.
// Choices beyond the generator's own use raw mt19937_64 output, which the
// standard fixes exactly, so they are the same on every platform.
EngineSessionOutcome run_engine_session(std::uint64_t seed) {
    MatchingEngine engine("GOLDEN");

    OrderGenerator::Config gen_config;
    gen_config.random_seed = seed;
    gen_config.price_band = 40;
    gen_config.max_quantity = 60;
    gen_config.account_count = kAccounts;
    OrderGenerator generator(gen_config);
    std::mt19937_64 rng(seed ^ 0x5EED5EEDULL);

    EngineSessionOutcome out;
    auto absorb = [&](const MatchingEngine::NewOrderResult& r) {
        out.hash.engine_result(r);
        out.trades += r.trades.size();
        out.self_trade_cancels += r.self_trade_cancelled.size();
        if (r.rejected) ++out.fok_rejects;
    };

    for (int i = 0; i < kEvents; ++i) {
        const auto event = generator.next();
        if (event.type == OrderGenerator::EventType::Add) {
            MatchingEngine::NewOrderRequest request{event.order_id, event.account, event.side, OrderType::Limit,
                                                    event.price, event.quantity, TimeInForce::GTC};
            const auto roll = rng() % 20;
            if (roll == 0) {
                request.type = OrderType::Market;
                request.time_in_force = TimeInForce::IOC;
            } else if (roll <= 2) {
                request.time_in_force = TimeInForce::IOC;
            } else if (roll <= 4) {
                request.time_in_force = TimeInForce::FOK;
            }
            absorb(engine.submit(request));
        } else if (engine.book().contains(event.order_id)) {
            // The generator doesn't know about fills, so its cancel may
            // name an order that has already gone.
            engine.cancel_order(event.order_id);
            out.hash.mix(1);
            out.hash.mix(event.order_id);
            ++out.cancels;
        } else {
            out.hash.mix(2);
            out.hash.mix(event.order_id);
            ++out.stale_cancels;
        }

        if (i % 53 == 0) {
            const auto resting = engine.book().resting_orders();
            if (!resting.empty()) {
                const Order target = resting[rng() % resting.size()];
                const Price new_price = target.price + static_cast<Price>(rng() % 9) - 4;
                const Quantity new_quantity = 1 + rng() % 60;
                out.hash.mix(3);
                out.hash.mix(target.id);
                absorb(engine.replace_order(target.id, new_price, new_quantity));
                ++out.replaces;
            }
        }
    }

    out.hash.book(engine.book());
    return out;
}

} // namespace

TEST(GoldenReplay, EngineSession_ExercisesEveryPath) {
    const auto out = run_engine_session(2026);
    EXPECT_GT(out.trades, 10'000u);
    EXPECT_GT(out.self_trade_cancels, 100u);
    EXPECT_GT(out.fok_rejects, 100u);
    EXPECT_GT(out.cancels, 1'000u);
    EXPECT_GT(out.stale_cancels, 1'000u);
    EXPECT_GT(out.replaces, 500u);
}

TEST(GoldenReplay, EngineSession_SameSeedSameHash_DifferentSeedDifferent) {
    EXPECT_EQ(run_engine_session(2026).hash.value(), run_engine_session(2026).hash.value());
    EXPECT_NE(run_engine_session(2026).hash.value(), run_engine_session(2027).hash.value());
}

// Pins the exact outcome of a seeded engine session: every trade,
// self-trade cancel, FOK reject, cancel and replace, then the final book.
TEST(GoldenReplay, EngineSession) {
    test::expect_golden(run_engine_session(2026).hash.value(), test::golden::kEngineSession, "kEngineSession");
}

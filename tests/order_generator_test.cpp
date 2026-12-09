#include "fulcrum/order_generator.hpp"

#include <gtest/gtest.h>

#include <stdexcept>
#include <unordered_map>
#include <unordered_set>

using namespace fulcrum;

TEST(OrderGeneratorTest, SameSeed_ProducesIdenticalSequence) {
    OrderGenerator::Config config;
    config.random_seed = 123;

    OrderGenerator gen_a(config);
    OrderGenerator gen_b(config);

    for (int i = 0; i < 200; ++i) {
        auto a = gen_a.next();
        auto b = gen_b.next();
        EXPECT_EQ(a.type, b.type);
        EXPECT_EQ(a.order_id, b.order_id);
        EXPECT_EQ(a.side, b.side);
        EXPECT_EQ(a.price, b.price);
        EXPECT_EQ(a.quantity, b.quantity);
        EXPECT_DOUBLE_EQ(a.timestamp_seconds, b.timestamp_seconds);
    }
}

TEST(OrderGeneratorTest, DifferentSeeds_ProduceDifferentSequences) {
    OrderGenerator::Config config_a;
    config_a.random_seed = 1;
    OrderGenerator::Config config_b;
    config_b.random_seed = 2;

    OrderGenerator gen_a(config_a);
    OrderGenerator gen_b(config_b);

    bool any_difference = false;
    for (int i = 0; i < 50; ++i) {
        auto a = gen_a.next();
        auto b = gen_b.next();
        if (a.order_id != b.order_id || a.price != b.price || a.type != b.type) {
            any_difference = true;
            break;
        }
    }
    EXPECT_TRUE(any_difference);
}

TEST(OrderGeneratorTest, CancelEvents_OnlyReferenceLiveOrders) {
    OrderGenerator::Config config;
    config.random_seed = 55;
    config.cancel_probability = 0.5;
    OrderGenerator generator(config);

    std::unordered_set<OrderId> live;
    for (int i = 0; i < 2000; ++i) {
        auto event = generator.next();
        if (event.type == OrderGenerator::EventType::Add) {
            live.insert(event.order_id);
        } else {
            ASSERT_TRUE(live.count(event.order_id)) << "Cancel referenced a non-live order";
            live.erase(event.order_id);
        }
    }
}

TEST(OrderGeneratorTest, GeneratedPricesStayWithinConfiguredBand) {
    OrderGenerator::Config config;
    config.random_seed = 9;
    config.start_mid_price = 5000;
    config.price_band = 20;
    OrderGenerator generator(config);

    for (int i = 0; i < 1000; ++i) {
        auto event = generator.next();
        if (event.type == OrderGenerator::EventType::Add) {
            EXPECT_GE(event.price, config.start_mid_price - config.price_band);
            EXPECT_LE(event.price, config.start_mid_price + config.price_band);
        }
    }
}

TEST(OrderGeneratorTest, GeneratedQuantitiesStayWithinConfiguredRange) {
    OrderGenerator::Config config;
    config.random_seed = 3;
    config.min_quantity = 5;
    config.max_quantity = 15;
    OrderGenerator generator(config);

    for (int i = 0; i < 1000; ++i) {
        auto event = generator.next();
        if (event.type == OrderGenerator::EventType::Add) {
            EXPECT_GE(event.quantity, config.min_quantity);
            EXPECT_LE(event.quantity, config.max_quantity);
        }
    }
}

TEST(OrderGeneratorTest, TimestampsAreNonDecreasing) {
    OrderGenerator::Config config;
    config.random_seed = 17;
    OrderGenerator generator(config);

    double last_time = 0.0;
    for (int i = 0; i < 500; ++i) {
        auto event = generator.next();
        EXPECT_GE(event.timestamp_seconds, last_time);
        last_time = event.timestamp_seconds;
    }
}

TEST(OrderGeneratorTest, Accounts_InRange_CancelCarriesOwner_SequenceUnchangedByAccountCount) {
    OrderGenerator::Config one;
    one.random_seed = 5;
    OrderGenerator::Config many = one;
    many.account_count = 4;
    OrderGenerator a(one), b(many);

    std::unordered_map<OrderId, AccountId> owner;
    bool saw_other_account = false;
    for (int i = 0; i < 2000; ++i) {
        auto ea = a.next();
        auto eb = b.next();
        // Accounts come from their own stream: everything else is identical.
        ASSERT_EQ(ea.type, eb.type);
        ASSERT_EQ(ea.order_id, eb.order_id);
        ASSERT_EQ(ea.price, eb.price);
        ASSERT_EQ(ea.quantity, eb.quantity);
        ASSERT_EQ(ea.timestamp_ns, eb.timestamp_ns);
        EXPECT_EQ(ea.account, 1u);
        ASSERT_GE(eb.account, 1u);
        ASSERT_LE(eb.account, 4u);
        if (eb.account != 1) saw_other_account = true;
        if (eb.type == OrderGenerator::EventType::Add) {
            owner[eb.order_id] = eb.account;
        } else {
            ASSERT_EQ(eb.account, owner.at(eb.order_id));
        }
    }
    EXPECT_TRUE(saw_other_account);
}

TEST(OrderGeneratorTest, TimestampNs_NonDecreasing_AndTracksSeconds) {
    OrderGenerator gen(OrderGenerator::Config{});
    Timestamp last = 0;
    for (int i = 0; i < 1000; ++i) {
        auto e = gen.next();
        ASSERT_GE(e.timestamp_ns, last);
        last = e.timestamp_ns;
        // Rounded per step, so it can drift from seconds by at most 0.5 ns a step.
        EXPECT_NEAR(static_cast<double>(e.timestamp_ns), e.timestamp_seconds * 1e9, 0.5 * (i + 1) + 1);
    }
}

TEST(OrderGeneratorTest, TimestampOverflow_Throws_InsteadOfWrapping) {
    OrderGenerator::Config huge_step;
    huge_step.mean_interarrival_seconds = 1e12; // ~1e21 ns: past int64 in one step
    OrderGenerator a(huge_step);
    EXPECT_THROW(a.next(), std::overflow_error);

    OrderGenerator::Config big_steps;
    big_steps.mean_interarrival_seconds = 1e9; // ~1e18 ns a step: the running sum overflows soon
    OrderGenerator b(big_steps);
    Timestamp last = 0;
    bool threw = false;
    for (int i = 0; i < 1000 && !threw; ++i) {
        try {
            const auto e = b.next();
            ASSERT_GE(e.timestamp_ns, last);
            last = e.timestamp_ns;
        } catch (const std::overflow_error&) {
            threw = true;
        }
    }
    EXPECT_TRUE(threw);
}

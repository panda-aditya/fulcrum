#include "fulcrum/order_generator.hpp"

#include <gtest/gtest.h>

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

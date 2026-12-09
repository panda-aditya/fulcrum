#include "fulcrum/order_book.hpp"
#include "fulcrum/order_generator.hpp"

#include <gtest/gtest.h>

#include <unordered_map>

using namespace fulcrum;

TEST(OrderBookTest, EmptyBookHasNoBestBidOrAsk) {
    OrderBook book("TEST");
    EXPECT_FALSE(book.best_bid().has_value());
    EXPECT_FALSE(book.best_ask().has_value());
    EXPECT_FALSE(book.spread().has_value());
    EXPECT_FALSE(book.mid_price().has_value());
}

TEST(OrderBookTest, AddOrder_SingleBuy_BecomesBestBid) {
    OrderBook book("TEST");
    book.add_order(1, Side::Buy, 10000, 50);

    ASSERT_TRUE(book.best_bid().has_value());
    EXPECT_EQ(*book.best_bid(), 10000);
    EXPECT_FALSE(book.best_ask().has_value());
    EXPECT_EQ(book.order_count(), 1u);
}

TEST(OrderBookTest, BestBidIsHighestPrice_BestAskIsLowestPrice) {
    OrderBook book("TEST");
    book.add_order(1, Side::Buy, 10000, 10);
    book.add_order(2, Side::Buy, 10005, 10); // better bid
    book.add_order(3, Side::Sell, 10020, 10);
    book.add_order(4, Side::Sell, 10015, 10); // better ask

    EXPECT_EQ(*book.best_bid(), 10005);
    EXPECT_EQ(*book.best_ask(), 10015);
}

TEST(OrderBookTest, SpreadAndMidPrice) {
    OrderBook book("TEST");
    book.add_order(1, Side::Buy, 10000, 10);
    book.add_order(2, Side::Sell, 10010, 10);

    ASSERT_TRUE(book.spread().has_value());
    EXPECT_EQ(*book.spread(), 10);
    ASSERT_TRUE(book.mid_price().has_value());
    EXPECT_DOUBLE_EQ(*book.mid_price(), 10005.0);
}

TEST(OrderBookTest, AddOrder_DuplicateId_Throws) {
    OrderBook book("TEST");
    book.add_order(1, Side::Buy, 10000, 10);
    EXPECT_THROW(book.add_order(1, Side::Sell, 10010, 5), std::invalid_argument);
}

TEST(OrderBookTest, AddOrder_ZeroQuantity_Throws) {
    OrderBook book("TEST");
    EXPECT_THROW(book.add_order(1, Side::Buy, 10000, 0), std::invalid_argument);
}

TEST(OrderBookTest, PriceTimePriority_SamePrice_FIFO) {
    OrderBook book("TEST");
    book.add_order(1, Side::Buy, 10000, 10);
    book.add_order(2, Side::Buy, 10000, 20);
    book.add_order(3, Side::Buy, 10000, 30);

    auto ids = book.orders_at(Side::Buy, 10000);
    ASSERT_EQ(ids.size(), 3u);
    EXPECT_EQ(ids[0], 1u);
    EXPECT_EQ(ids[1], 2u);
    EXPECT_EQ(ids[2], 3u);
}

TEST(OrderBookTest, FrontAt_ReturnsEarliestOrder) {
    OrderBook book("TEST");
    book.add_order(1, Side::Buy, 10000, 10);
    book.add_order(2, Side::Buy, 10000, 20);

    auto front = book.front_at(Side::Buy, 10000);
    ASSERT_TRUE(front.has_value());
    EXPECT_EQ(*front, 1u);
}

TEST(OrderBookTest, FrontAt_EmptyLevel_ReturnsNullopt) {
    OrderBook book("TEST");
    EXPECT_FALSE(book.front_at(Side::Buy, 10000).has_value());
}

TEST(OrderBookTest, CancelOrder_RemovesIt) {
    OrderBook book("TEST");
    book.add_order(1, Side::Buy, 10000, 10);
    book.cancel_order(1);

    EXPECT_FALSE(book.contains(1));
    EXPECT_EQ(book.order_count(), 0u);
    EXPECT_FALSE(book.best_bid().has_value());
}

TEST(OrderBookTest, CancelOrder_NotFound_Throws) {
    OrderBook book("TEST");
    EXPECT_THROW(book.cancel_order(999), std::invalid_argument);
}

TEST(OrderBookTest, CancelOrder_LeavesOtherOrdersAtSameLevel) {
    OrderBook book("TEST");
    book.add_order(1, Side::Buy, 10000, 10);
    book.add_order(2, Side::Buy, 10000, 20);
    book.cancel_order(1);

    auto ids = book.orders_at(Side::Buy, 10000);
    ASSERT_EQ(ids.size(), 1u);
    EXPECT_EQ(ids[0], 2u);
}

TEST(OrderBookTest, CancelOrder_EmptyingLevel_RemovesLevel) {
    OrderBook book("TEST");
    book.add_order(1, Side::Buy, 10000, 10);
    book.add_order(2, Side::Buy, 9995, 10);
    book.cancel_order(1); // empties the 10000 level

    ASSERT_TRUE(book.best_bid().has_value());
    EXPECT_EQ(*book.best_bid(), 9995); // best bid moved down, 10000 level is gone
    EXPECT_EQ(book.depth_at(Side::Buy, 10000), 0u);
}

TEST(OrderBookTest, ModifyOrder_SamePriceQuantityDecrease_KeepsPriority) {
    OrderBook book("TEST");
    book.add_order(1, Side::Buy, 10000, 50);
    book.add_order(2, Side::Buy, 10000, 30);

    book.modify_order(1, 10000, 10); // shrink order 1, same price

    auto ids = book.orders_at(Side::Buy, 10000);
    ASSERT_EQ(ids.size(), 2u);
    EXPECT_EQ(ids[0], 1u); // still first
    EXPECT_EQ(book.get_order(1).quantity, 10u);
}

TEST(OrderBookTest, ModifyOrder_QuantityIncrease_LosesPriority) {
    OrderBook book("TEST");
    book.add_order(1, Side::Buy, 10000, 10);
    book.add_order(2, Side::Buy, 10000, 30);

    book.modify_order(1, 10000, 50); // grow order 1, same price -> loses priority

    auto ids = book.orders_at(Side::Buy, 10000);
    ASSERT_EQ(ids.size(), 2u);
    EXPECT_EQ(ids[0], 2u); // order 2 now first
    EXPECT_EQ(ids[1], 1u);
    EXPECT_EQ(book.get_order(1).quantity, 50u);
}

TEST(OrderBookTest, ModifyOrder_PriceChange_MovesLevelsAndLosesPriority) {
    OrderBook book("TEST");
    book.add_order(1, Side::Buy, 10000, 10);
    book.modify_order(1, 10005, 10);

    EXPECT_EQ(book.depth_at(Side::Buy, 10000), 0u);
    EXPECT_EQ(book.depth_at(Side::Buy, 10005), 10u);
    EXPECT_EQ(*book.best_bid(), 10005);
}

TEST(OrderBookTest, ModifyOrder_NotFound_Throws) {
    OrderBook book("TEST");
    EXPECT_THROW(book.modify_order(999, 10000, 10), std::invalid_argument);
}

TEST(OrderBookTest, ModifyOrder_ZeroQuantity_Throws) {
    OrderBook book("TEST");
    book.add_order(1, Side::Buy, 10000, 10);
    EXPECT_THROW(book.modify_order(1, 10000, 0), std::invalid_argument);
}

TEST(OrderBookTest, ReduceQuantity_PartialFill_UpdatesRemainingQuantity) {
    OrderBook book("TEST");
    book.add_order(1, Side::Buy, 10000, 100);
    book.reduce_quantity(1, 40);

    EXPECT_TRUE(book.contains(1));
    EXPECT_EQ(book.get_order(1).quantity, 60u);
}

TEST(OrderBookTest, ReduceQuantity_FullFill_RemovesOrder) {
    OrderBook book("TEST");
    book.add_order(1, Side::Buy, 10000, 100);
    book.reduce_quantity(1, 100);

    EXPECT_FALSE(book.contains(1));
    EXPECT_FALSE(book.best_bid().has_value());
}

TEST(OrderBookTest, ReduceQuantity_ExceedsResting_Throws) {
    OrderBook book("TEST");
    book.add_order(1, Side::Buy, 10000, 100);
    EXPECT_THROW(book.reduce_quantity(1, 150), std::invalid_argument);
}

TEST(OrderBookTest, ReduceQuantity_NotFound_Throws) {
    OrderBook book("TEST");
    EXPECT_THROW(book.reduce_quantity(999, 10), std::invalid_argument);
}

TEST(OrderBookTest, DepthAtPrice_SumsAllOrdersAtThatLevel) {
    OrderBook book("TEST");
    book.add_order(1, Side::Buy, 10000, 10);
    book.add_order(2, Side::Buy, 10000, 20);
    book.add_order(3, Side::Buy, 9995, 5);

    EXPECT_EQ(book.depth_at(Side::Buy, 10000), 30u);
    EXPECT_EQ(book.depth_at(Side::Buy, 9995), 5u);
    EXPECT_EQ(book.depth_at(Side::Buy, 12345), 0u); // no orders there
}

TEST(OrderBookTest, TotalDepth_SumsAcrossAllLevels) {
    OrderBook book("TEST");
    book.add_order(1, Side::Buy, 10000, 10);
    book.add_order(2, Side::Buy, 9995, 20);
    book.add_order(3, Side::Sell, 10010, 15);

    EXPECT_EQ(book.total_depth(Side::Buy), 30u);
    EXPECT_EQ(book.total_depth(Side::Sell), 15u);
}

TEST(OrderBookTest, BidLevels_OrderedBestFirst_RespectsMaxLevels) {
    OrderBook book("TEST");
    book.add_order(1, Side::Buy, 10000, 10);
    book.add_order(2, Side::Buy, 10005, 10);
    book.add_order(3, Side::Buy, 9995, 10);

    auto levels = book.bid_levels(2);
    ASSERT_EQ(levels.size(), 2u);
    EXPECT_EQ(levels[0].first, 10005);
    EXPECT_EQ(levels[1].first, 10000);
}

TEST(OrderBookTest, AskLevels_OrderedBestFirst) {
    OrderBook book("TEST");
    book.add_order(1, Side::Sell, 10020, 10);
    book.add_order(2, Side::Sell, 10010, 10);

    auto levels = book.ask_levels(10);
    ASSERT_EQ(levels.size(), 2u);
    EXPECT_EQ(levels[0].first, 10010);
    EXPECT_EQ(levels[1].first, 10020);
}

TEST(OrderBookTest, CrossedBook_IsAllowed_MatchingIsNotThisComponentsJob) {
    // A bare order book does not prevent or resolve a crossed market.
    // That's MatchingEngine's job, deliberately kept separate. This test
    // documents that as intended behavior, not a bug.
    OrderBook book("TEST");
    book.add_order(1, Side::Buy, 10010, 10);
    book.add_order(2, Side::Sell, 10000, 10);

    EXPECT_EQ(*book.best_bid(), 10010);
    EXPECT_EQ(*book.best_ask(), 10000);
    EXPECT_LT(*book.best_ask(), *book.best_bid()); // crossed, and that's fine here
}

TEST(OrderBookTest, StressTest_RandomAddsAndCancels_InvariantsHold) {
    OrderBook book("STRESS");
    OrderGenerator::Config config;
    config.random_seed = 7;
    OrderGenerator generator(config);

    Quantity total_added = 0;
    Quantity total_cancelled = 0;
    std::unordered_map<OrderId, Quantity> live;

    for (int i = 0; i < 5000; ++i) {
        auto event = generator.next();
        if (event.type == OrderGenerator::EventType::Add) {
            book.add_order(event.order_id, event.side, event.price, event.quantity);
            live[event.order_id] = event.quantity;
            total_added += event.quantity;
        } else {
            auto it = live.find(event.order_id);
            ASSERT_NE(it, live.end());
            book.cancel_order(event.order_id);
            total_cancelled += it->second;
            live.erase(it);
        }
    }

    EXPECT_EQ(book.order_count(), live.size());

    const Quantity expected_remaining = total_added - total_cancelled;
    EXPECT_EQ(book.total_depth(Side::Buy) + book.total_depth(Side::Sell), expected_remaining);
}

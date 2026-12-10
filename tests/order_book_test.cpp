#include "fulcrum/order_book.hpp"
#include "fulcrum/order_generator.hpp"

#include <gtest/gtest.h>

#include <iterator>
#include <limits>
#include <type_traits>
#include <map>
#include <random>
#include <unordered_map>

using namespace fulcrum;

namespace {
constexpr AccountId kAccount = 1;
} // namespace

TEST(OrderBookTest, EmptyBookHasNoBestBidOrAsk) {
    OrderBook book("TEST");
    EXPECT_FALSE(book.best_bid().has_value());
    EXPECT_FALSE(book.best_ask().has_value());
    EXPECT_FALSE(book.spread().has_value());
    EXPECT_FALSE(book.mid_price().has_value());
}

TEST(OrderBookTest, AddOrder_SingleBuy_BecomesBestBid) {
    OrderBook book("TEST");
    book.add_order(1, kAccount, Side::Buy, 10000, 50);

    ASSERT_TRUE(book.best_bid().has_value());
    EXPECT_EQ(*book.best_bid(), 10000);
    EXPECT_FALSE(book.best_ask().has_value());
    EXPECT_EQ(book.order_count(), 1u);
}

TEST(OrderBookTest, BestBidIsHighestPrice_BestAskIsLowestPrice) {
    OrderBook book("TEST");
    book.add_order(1, kAccount, Side::Buy, 10000, 10);
    book.add_order(2, kAccount, Side::Buy, 10005, 10); // better bid
    book.add_order(3, kAccount, Side::Sell, 10020, 10);
    book.add_order(4, kAccount, Side::Sell, 10015, 10); // better ask

    EXPECT_EQ(*book.best_bid(), 10005);
    EXPECT_EQ(*book.best_ask(), 10015);
}

TEST(OrderBookTest, SpreadAndMidPrice) {
    OrderBook book("TEST");
    book.add_order(1, kAccount, Side::Buy, 10000, 10);
    book.add_order(2, kAccount, Side::Sell, 10010, 10);

    ASSERT_TRUE(book.spread().has_value());
    EXPECT_EQ(*book.spread(), 10);
    ASSERT_TRUE(book.mid_price().has_value());
    EXPECT_DOUBLE_EQ(*book.mid_price(), 10005.0);
}

TEST(OrderBookTest, AddOrder_DuplicateId_Throws) {
    OrderBook book("TEST");
    book.add_order(1, kAccount, Side::Buy, 10000, 10);
    EXPECT_THROW(book.add_order(1, kAccount, Side::Sell, 10010, 5), std::invalid_argument);
}

TEST(OrderBookTest, AddOrder_ZeroQuantity_Throws) {
    OrderBook book("TEST");
    EXPECT_THROW(book.add_order(1, kAccount, Side::Buy, 10000, 0), std::invalid_argument);
}

TEST(OrderBookTest, PriceTimePriority_SamePrice_FIFO) {
    OrderBook book("TEST");
    book.add_order(1, kAccount, Side::Buy, 10000, 10);
    book.add_order(2, kAccount, Side::Buy, 10000, 20);
    book.add_order(3, kAccount, Side::Buy, 10000, 30);

    auto ids = book.orders_at(Side::Buy, 10000);
    ASSERT_EQ(ids.size(), 3u);
    EXPECT_EQ(ids[0], 1u);
    EXPECT_EQ(ids[1], 2u);
    EXPECT_EQ(ids[2], 3u);
}

TEST(OrderBookTest, FrontAt_ReturnsEarliestOrder) {
    OrderBook book("TEST");
    book.add_order(1, kAccount, Side::Buy, 10000, 10);
    book.add_order(2, kAccount, Side::Buy, 10000, 20);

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
    book.add_order(1, kAccount, Side::Buy, 10000, 10);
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
    book.add_order(1, kAccount, Side::Buy, 10000, 10);
    book.add_order(2, kAccount, Side::Buy, 10000, 20);
    book.cancel_order(1);

    auto ids = book.orders_at(Side::Buy, 10000);
    ASSERT_EQ(ids.size(), 1u);
    EXPECT_EQ(ids[0], 2u);
}

TEST(OrderBookTest, CancelOrder_EmptyingLevel_RemovesLevel) {
    OrderBook book("TEST");
    book.add_order(1, kAccount, Side::Buy, 10000, 10);
    book.add_order(2, kAccount, Side::Buy, 9995, 10);
    book.cancel_order(1); // empties the 10000 level

    ASSERT_TRUE(book.best_bid().has_value());
    EXPECT_EQ(*book.best_bid(), 9995); // best bid moved down, 10000 level is gone
    EXPECT_EQ(book.depth_at(Side::Buy, 10000), 0u);
}

TEST(OrderBookTest, ModifyOrder_SamePriceQuantityDecrease_KeepsPriority) {
    OrderBook book("TEST");
    book.add_order(1, kAccount, Side::Buy, 10000, 50);
    book.add_order(2, kAccount, Side::Buy, 10000, 30);

    book.modify_order(1, 10000, 10); // shrink order 1, same price

    auto ids = book.orders_at(Side::Buy, 10000);
    ASSERT_EQ(ids.size(), 2u);
    EXPECT_EQ(ids[0], 1u); // still first
    EXPECT_EQ(book.get_order(1).quantity, 10u);
}

TEST(OrderBookTest, ModifyOrder_QuantityIncrease_LosesPriority) {
    OrderBook book("TEST");
    book.add_order(1, kAccount, Side::Buy, 10000, 10);
    book.add_order(2, kAccount, Side::Buy, 10000, 30);

    book.modify_order(1, 10000, 50); // grow order 1, same price -> loses priority

    auto ids = book.orders_at(Side::Buy, 10000);
    ASSERT_EQ(ids.size(), 2u);
    EXPECT_EQ(ids[0], 2u); // order 2 now first
    EXPECT_EQ(ids[1], 1u);
    EXPECT_EQ(book.get_order(1).quantity, 50u);
}

TEST(OrderBookTest, ModifyOrder_PriceChange_MovesLevelsAndLosesPriority) {
    OrderBook book("TEST");
    book.add_order(1, kAccount, Side::Buy, 10000, 10);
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
    book.add_order(1, kAccount, Side::Buy, 10000, 10);
    EXPECT_THROW(book.modify_order(1, 10000, 0), std::invalid_argument);
}

TEST(OrderBookTest, ReduceQuantity_PartialFill_UpdatesRemainingQuantity) {
    OrderBook book("TEST");
    book.add_order(1, kAccount, Side::Buy, 10000, 100);
    book.reduce_quantity(1, 40);

    EXPECT_TRUE(book.contains(1));
    EXPECT_EQ(book.get_order(1).quantity, 60u);
}

TEST(OrderBookTest, ReduceQuantity_FullFill_RemovesOrder) {
    OrderBook book("TEST");
    book.add_order(1, kAccount, Side::Buy, 10000, 100);
    book.reduce_quantity(1, 100);

    EXPECT_FALSE(book.contains(1));
    EXPECT_FALSE(book.best_bid().has_value());
}

TEST(OrderBookTest, ReduceQuantity_ExceedsResting_Throws) {
    OrderBook book("TEST");
    book.add_order(1, kAccount, Side::Buy, 10000, 100);
    EXPECT_THROW(book.reduce_quantity(1, 150), std::invalid_argument);
}

TEST(OrderBookTest, ReduceQuantity_NotFound_Throws) {
    OrderBook book("TEST");
    EXPECT_THROW(book.reduce_quantity(999, 10), std::invalid_argument);
}

TEST(OrderBookTest, DepthAtPrice_SumsAllOrdersAtThatLevel) {
    OrderBook book("TEST");
    book.add_order(1, kAccount, Side::Buy, 10000, 10);
    book.add_order(2, kAccount, Side::Buy, 10000, 20);
    book.add_order(3, kAccount, Side::Buy, 9995, 5);

    EXPECT_EQ(book.depth_at(Side::Buy, 10000), 30u);
    EXPECT_EQ(book.depth_at(Side::Buy, 9995), 5u);
    EXPECT_EQ(book.depth_at(Side::Buy, 12345), 0u); // no orders there
}

TEST(OrderBookTest, TotalDepth_SumsAcrossAllLevels) {
    OrderBook book("TEST");
    book.add_order(1, kAccount, Side::Buy, 10000, 10);
    book.add_order(2, kAccount, Side::Buy, 9995, 20);
    book.add_order(3, kAccount, Side::Sell, 10010, 15);

    EXPECT_EQ(book.total_depth(Side::Buy), 30u);
    EXPECT_EQ(book.total_depth(Side::Sell), 15u);
}

TEST(OrderBookTest, BidLevels_OrderedBestFirst_RespectsMaxLevels) {
    OrderBook book("TEST");
    book.add_order(1, kAccount, Side::Buy, 10000, 10);
    book.add_order(2, kAccount, Side::Buy, 10005, 10);
    book.add_order(3, kAccount, Side::Buy, 9995, 10);

    auto levels = book.bid_levels(2);
    ASSERT_EQ(levels.size(), 2u);
    EXPECT_EQ(levels[0].first, 10005);
    EXPECT_EQ(levels[1].first, 10000);
}

TEST(OrderBookTest, AskLevels_OrderedBestFirst) {
    OrderBook book("TEST");
    book.add_order(1, kAccount, Side::Sell, 10020, 10);
    book.add_order(2, kAccount, Side::Sell, 10010, 10);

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
    book.add_order(1, kAccount, Side::Buy, 10010, 10);
    book.add_order(2, kAccount, Side::Sell, 10000, 10);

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
            book.add_order(event.order_id, kAccount, event.side, event.price, event.quantity);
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

// --- Accounts and open quantity ---

TEST(OrderBookTest, GetOrder_CarriesAccount) {
    OrderBook book("TEST");
    book.add_order(1, 7, Side::Buy, 10000, 10);
    EXPECT_EQ(book.get_order(1).account, 7u);
}

TEST(OrderBookTest, OpenQuantity_UnknownAccount_IsZero) {
    OrderBook book("TEST");
    EXPECT_EQ(book.open_quantity(42, Side::Buy), 0u);
    EXPECT_EQ(book.open_quantity(42, Side::Sell), 0u);
}

TEST(OrderBookTest, OpenQuantity_SeparatesAccountsAndSides) {
    OrderBook book("TEST");
    book.add_order(1, 7, Side::Buy, 10000, 10);
    book.add_order(2, 7, Side::Buy, 9995, 20);
    book.add_order(3, 7, Side::Sell, 10010, 5);
    book.add_order(4, 8, Side::Buy, 10000, 40);

    EXPECT_EQ(book.open_quantity(7, Side::Buy), 30u);
    EXPECT_EQ(book.open_quantity(7, Side::Sell), 5u);
    EXPECT_EQ(book.open_quantity(8, Side::Buy), 40u);
    EXPECT_EQ(book.open_quantity(8, Side::Sell), 0u);
}

TEST(OrderBookTest, OpenQuantity_Cancel_SubtractsRemaining) {
    OrderBook book("TEST");
    book.add_order(1, 7, Side::Buy, 10000, 10);
    book.add_order(2, 7, Side::Buy, 10000, 20);
    book.cancel_order(1);
    EXPECT_EQ(book.open_quantity(7, Side::Buy), 20u);
    book.cancel_order(2);
    EXPECT_EQ(book.open_quantity(7, Side::Buy), 0u);
}

TEST(OrderBookTest, OpenQuantity_PartialThenFullFill) {
    OrderBook book("TEST");
    book.add_order(1, 7, Side::Sell, 10000, 100);
    book.reduce_quantity(1, 40);
    EXPECT_EQ(book.open_quantity(7, Side::Sell), 60u);
    // The full fill falls through to cancel_order with nothing left resting:
    // the remaining 60 must be subtracted exactly once.
    book.reduce_quantity(1, 60);
    EXPECT_EQ(book.open_quantity(7, Side::Sell), 0u);
    EXPECT_FALSE(book.contains(1));
}

TEST(OrderBookTest, OpenQuantity_PartialFillThenCancel) {
    OrderBook book("TEST");
    book.add_order(1, 7, Side::Buy, 10000, 100);
    book.reduce_quantity(1, 30);
    book.cancel_order(1);
    EXPECT_EQ(book.open_quantity(7, Side::Buy), 0u);
}

TEST(OrderBookTest, OpenQuantity_ModifyInPlaceDecrease) {
    OrderBook book("TEST");
    book.add_order(1, 7, Side::Buy, 10000, 50);
    book.modify_order(1, 10000, 20); // keeps priority, adjusted in place
    EXPECT_EQ(book.open_quantity(7, Side::Buy), 20u);
}

TEST(OrderBookTest, OpenQuantity_ModifyRepriceAndIncrease_KeepAccount) {
    OrderBook book("TEST");
    book.add_order(1, 7, Side::Sell, 10010, 50);
    book.modify_order(1, 10020, 50); // reprice: cancel + re-add
    EXPECT_EQ(book.open_quantity(7, Side::Sell), 50u);
    EXPECT_EQ(book.get_order(1).account, 7u);

    book.modify_order(1, 10020, 80); // increase: cancel + re-add
    EXPECT_EQ(book.open_quantity(7, Side::Sell), 80u);
    EXPECT_EQ(book.get_order(1).account, 7u);
}

TEST(OrderBookTest, StressTest_OpenQuantity_MatchesBruteForceAfterEveryOperation) {
    // Random adds, cancels, partial/full fills and modifies (in-place
    // decreases, increases, reprices) across several accounts. After every
    // operation, the book's O(1) counters must equal a sum over a model of
    // what should be resting.
    OrderBook book("STRESS");
    std::mt19937_64 rng(11);
    constexpr AccountId kAccounts = 5;

    struct Live { AccountId account; Side side; Quantity quantity; };
    std::map<OrderId, Live> model; // ordered, so picking "the n-th live order" is deterministic
    OrderId next_id = 1;

    auto pick = [&]() {
        auto it = model.begin();
        std::advance(it, static_cast<long>(rng() % model.size()));
        return it;
    };

    for (int step = 0; step < 5000; ++step) {
        const auto action = model.empty() ? 0 : rng() % 5;
        if (action == 0) {
            const OrderId id = next_id++;
            const AccountId account = static_cast<AccountId>(rng() % kAccounts) + 1;
            const Side side = (rng() % 2) ? Side::Buy : Side::Sell;
            const Price price = 10000 + static_cast<Price>(rng() % 21) - 10;
            const Quantity qty = 1 + rng() % 100;
            book.add_order(id, account, side, price, qty);
            model[id] = {account, side, qty};
        } else if (action == 1) {
            auto it = pick();
            book.cancel_order(it->first);
            model.erase(it);
        } else if (action == 2) {
            auto it = pick();
            const Quantity fill = 1 + rng() % it->second.quantity; // sometimes the whole order
            book.reduce_quantity(it->first, fill);
            it->second.quantity -= fill;
            if (it->second.quantity == 0) model.erase(it);
        } else {
            auto it = pick();
            const Order& current = book.get_order(it->first);
            const bool reprice = (action == 4);
            const Price new_price = reprice ? current.price + 1 : current.price;
            const Quantity new_qty = 1 + rng() % 120; // decrease, equal or increase
            book.modify_order(it->first, new_price, new_qty);
            it->second.quantity = new_qty;
        }

        for (AccountId account = 1; account <= kAccounts; ++account) {
            Quantity expected_buy = 0, expected_sell = 0;
            for (const auto& [id, live] : model) {
                if (live.account != account) continue;
                (live.side == Side::Buy ? expected_buy : expected_sell) += live.quantity;
            }
            ASSERT_EQ(book.open_quantity(account, Side::Buy), expected_buy) << "step " << step;
            ASSERT_EQ(book.open_quantity(account, Side::Sell), expected_sell) << "step " << step;
        }
    }
    EXPECT_EQ(book.order_count(), model.size());
}

TEST(OrderBookTest, RestingOrders_InSequenceOrder_AndOrdersOfAccount) {
    OrderBook book("TEST");
    book.add_order(30, 7, Side::Buy, 10000, 10);
    book.add_order(10, 8, Side::Sell, 10010, 10);
    book.add_order(20, 7, Side::Sell, 10020, 10);
    book.modify_order(30, 9995, 10); // reprice: loses priority, gets a new (later) seq

    auto all = book.resting_orders();
    ASSERT_EQ(all.size(), 3u);
    EXPECT_EQ(all[0].id, 10u);
    EXPECT_EQ(all[1].id, 20u);
    EXPECT_EQ(all[2].id, 30u);
    EXPECT_EQ(book.orders_of(7), (std::vector<OrderId>{20, 30}));
    EXPECT_EQ(book.orders_of(8), (std::vector<OrderId>{10}));
    EXPECT_TRUE(book.orders_of(9).empty());
}

TEST(OrderBookTest, ForEachOrder_BestPriceFirst_TimePriorityWithinAPrice) {
    OrderBook book("TEST");
    book.add_order(1, 1, Side::Buy, 9990, 5);
    book.add_order(2, 1, Side::Buy, 10000, 5);
    book.add_order(3, 2, Side::Buy, 9990, 5);
    book.add_order(4, 2, Side::Buy, 10000, 5);
    book.add_order(5, 1, Side::Sell, 10020, 5);
    book.add_order(6, 1, Side::Sell, 10010, 5);
    book.add_order(7, 2, Side::Sell, 10010, 5);

    std::vector<OrderId> bids, asks;
    book.for_each_order(Side::Buy, [&](const Order& o) { bids.push_back(o.id); return true; });
    book.for_each_order(Side::Sell, [&](const Order& o) { asks.push_back(o.id); return true; });
    EXPECT_EQ(bids, (std::vector<OrderId>{2, 4, 1, 3})); // highest bid first
    EXPECT_EQ(asks, (std::vector<OrderId>{6, 7, 5}));    // lowest ask first
}

TEST(OrderBookTest, ForEachOrder_StopsWhenVisitReturnsFalse) {
    OrderBook book("TEST");
    for (OrderId id = 1; id <= 10; ++id) book.add_order(id, 1, Side::Sell, 10000 + static_cast<Price>(id), 1);

    std::vector<OrderId> seen;
    book.for_each_order(Side::Sell, [&](const Order& o) {
        seen.push_back(o.id);
        return seen.size() < 3;
    });
    EXPECT_EQ(seen, (std::vector<OrderId>{1, 2, 3}));
}

TEST(OrderBookTest, ForEachOrder_EmptySide_VisitsNothing) {
    OrderBook book("TEST");
    book.add_order(1, 1, Side::Buy, 10000, 5);
    int visits = 0;
    book.for_each_order(Side::Sell, [&](const Order&) { ++visits; return true; });
    EXPECT_EQ(visits, 0);
}

// --- copy/move contract and open-quantity capacity ---

static_assert(!std::is_copy_constructible_v<OrderBook>, "a copy's level iterators would point into the original");
static_assert(!std::is_copy_assignable_v<OrderBook>);
static_assert(std::is_nothrow_move_constructible_v<OrderBook>);
static_assert(std::is_nothrow_move_assignable_v<OrderBook>);

TEST(OrderBookTest, Move_KeepsOrdersUsable) {
    OrderBook source("TEST");
    source.add_order(1, 7, Side::Buy, 10000, 10);
    source.add_order(2, 8, Side::Buy, 10000, 20);
    source.add_order(3, 7, Side::Sell, 10010, 5);

    OrderBook moved(std::move(source));
    moved.cancel_order(1);       // erases through a stored list iterator
    moved.reduce_quantity(2, 5); // partial fill
    moved.modify_order(3, 10020, 5);
    EXPECT_EQ(moved.front_at(Side::Buy, 10000), OrderId{2});
    EXPECT_EQ(moved.depth_at(Side::Buy, 10000), 15u);
    EXPECT_EQ(moved.open_quantity(7, Side::Buy), 0u);

    OrderBook assigned("OTHER");
    assigned = std::move(moved);
    assigned.cancel_order(2);
    assigned.cancel_order(3);
    EXPECT_EQ(assigned.order_count(), 0u);
}

TEST(OrderBookTest, AddThatWouldOverflowOpenQuantity_Throws_BookUnchanged) {
    constexpr Quantity kMax = std::numeric_limits<Quantity>::max();
    OrderBook book("TEST");
    book.add_order(1, 7, Side::Buy, 10000, kMax);
    EXPECT_THROW(book.add_order(2, 7, Side::Buy, 9990, 1), std::overflow_error);
    EXPECT_FALSE(book.contains(2));
    EXPECT_EQ(book.order_count(), 1u);
    EXPECT_EQ(book.open_quantity(7, Side::Buy), kMax);

    book.add_order(3, 7, Side::Sell, 10010, 1); // the other side has its own counter
    book.add_order(4, 8, Side::Buy, 9990, 1);   // so does another account
    book.cancel_order(1);
    EXPECT_EQ(book.open_quantity(7, Side::Buy), 0u);
}

TEST(OrderBookTest, ModifyThatWouldOverflowOpenQuantity_Throws_KeepsPriority) {
    constexpr Quantity kMax = std::numeric_limits<Quantity>::max();
    OrderBook book("TEST");
    book.add_order(1, 7, Side::Buy, 10000, 1);
    book.add_order(2, 8, Side::Buy, 10000, 5);       // queued behind order 1
    book.add_order(3, 7, Side::Buy, 9990, kMax - 1); // account 7 now at the limit

    EXPECT_THROW(book.modify_order(1, 10000, 2), std::overflow_error);
    EXPECT_THROW(book.modify_order(1, 9980, 2), std::overflow_error);
    EXPECT_EQ(book.front_at(Side::Buy, 10000), OrderId{1}); // still first in the queue
    EXPECT_EQ(book.get_order(1).quantity, 1u);
    EXPECT_EQ(book.open_quantity(7, Side::Buy), kMax);

    book.modify_order(1, 9980, 1); // same size elsewhere fits
    EXPECT_EQ(book.get_order(1).price, 9980);
}

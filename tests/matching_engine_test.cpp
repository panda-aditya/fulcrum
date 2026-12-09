#include "fulcrum/matching_engine.hpp"
#include "fulcrum/order_generator.hpp"

#include <gtest/gtest.h>

using namespace fulcrum;

namespace {

// Unless a test says otherwise, every order belongs to its own account, so
// no two orders in these tests ever share an owner (and self-trade
// prevention never kicks in by accident).
AccountId account_of(OrderId id) { return static_cast<AccountId>(id); }

MatchingEngine::NewOrderRequest limit_order(OrderId id, Side side, Price price, Quantity qty,
                                             TimeInForce tif = TimeInForce::GTC) {
    return MatchingEngine::NewOrderRequest{id, account_of(id), side, OrderType::Limit, price, qty, tif};
}

MatchingEngine::NewOrderRequest market_order(OrderId id, Side side, Quantity qty,
                                              TimeInForce tif = TimeInForce::IOC) {
    return MatchingEngine::NewOrderRequest{id, account_of(id), side, OrderType::Market, 0, qty, tif};
}

MatchingEngine::NewOrderRequest limit_order_for(AccountId account, OrderId id, Side side, Price price,
                                                Quantity qty, TimeInForce tif = TimeInForce::GTC) {
    return MatchingEngine::NewOrderRequest{id, account, side, OrderType::Limit, price, qty, tif};
}

} // namespace

TEST(MatchingEngineTest, LimitOrder_NoCross_RestsOnBook) {
    MatchingEngine engine("TEST");
    auto result = engine.submit(limit_order(1, Side::Buy, 10000, 50));

    EXPECT_TRUE(result.trades.empty());
    EXPECT_EQ(result.resting_quantity, 50u);
    EXPECT_EQ(*engine.book().best_bid(), 10000);
}

TEST(MatchingEngineTest, LimitOrder_FullyCrosses_FillsBothCompletely) {
    MatchingEngine engine("TEST");
    engine.submit(limit_order(1, Side::Sell, 10010, 50));
    auto result = engine.submit(limit_order(2, Side::Buy, 10010, 50));

    ASSERT_EQ(result.trades.size(), 1u);
    EXPECT_EQ(result.trades[0].price, 10010);
    EXPECT_EQ(result.trades[0].quantity, 50u);
    EXPECT_EQ(result.trades[0].buy_order_id, 2u);
    EXPECT_EQ(result.trades[0].sell_order_id, 1u);
    EXPECT_EQ(result.trades[0].aggressor_order_id, 2u);
    EXPECT_EQ(result.resting_quantity, 0u);
    EXPECT_FALSE(engine.book().contains(1));
    EXPECT_FALSE(engine.book().contains(2));
}

TEST(MatchingEngineTest, LimitOrder_PartialCross_RestsRemainder) {
    MatchingEngine engine("TEST");
    engine.submit(limit_order(1, Side::Sell, 10010, 30));
    auto result = engine.submit(limit_order(2, Side::Buy, 10010, 50));

    ASSERT_EQ(result.trades.size(), 1u);
    EXPECT_EQ(result.trades[0].quantity, 30u);
    EXPECT_EQ(result.resting_quantity, 20u);
    EXPECT_FALSE(engine.book().contains(1));
    ASSERT_TRUE(engine.book().contains(2));
    EXPECT_EQ(engine.book().get_order(2).quantity, 20u);
}

TEST(MatchingEngineTest, ExecutionPrice_IsRestingOrdersPrice_NotAggressorsPrice) {
    MatchingEngine engine("TEST");
    engine.submit(limit_order(1, Side::Sell, 10005, 50)); // resting ask, better than the incoming buy's limit
    auto result = engine.submit(limit_order(2, Side::Buy, 10010, 50)); // willing to pay more, but shouldn't have to

    ASSERT_EQ(result.trades.size(), 1u);
    EXPECT_EQ(result.trades[0].price, 10005); // price improvement: executes at the better resting price
}

TEST(MatchingEngineTest, WalksTimePriority_AtSameLevel_FrontOrderFirst) {
    MatchingEngine engine("TEST");
    engine.submit(limit_order(1, Side::Sell, 10010, 20)); // first at this level
    engine.submit(limit_order(2, Side::Sell, 10010, 30)); // second at this level
    auto result = engine.submit(limit_order(3, Side::Buy, 10010, 35));

    ASSERT_EQ(result.trades.size(), 2u);
    EXPECT_EQ(result.trades[0].sell_order_id, 1u); // earlier order filled first
    EXPECT_EQ(result.trades[0].quantity, 20u);      // fully
    EXPECT_EQ(result.trades[1].sell_order_id, 2u);
    EXPECT_EQ(result.trades[1].quantity, 15u);      // partially
    EXPECT_FALSE(engine.book().contains(1));
    ASSERT_TRUE(engine.book().contains(2));
    EXPECT_EQ(engine.book().get_order(2).quantity, 15u);
}

TEST(MatchingEngineTest, WalksMultiplePriceLevels_BestFirst) {
    MatchingEngine engine("TEST");
    engine.submit(limit_order(1, Side::Sell, 10015, 20));
    engine.submit(limit_order(2, Side::Sell, 10010, 20)); // better price, fills first despite arriving second
    auto result = engine.submit(limit_order(3, Side::Buy, 10020, 30));

    ASSERT_EQ(result.trades.size(), 2u);
    EXPECT_EQ(result.trades[0].price, 10010);
    EXPECT_EQ(result.trades[0].quantity, 20u);
    EXPECT_EQ(result.trades[1].price, 10015);
    EXPECT_EQ(result.trades[1].quantity, 10u);
    EXPECT_EQ(result.resting_quantity, 0u);
}

TEST(MatchingEngineTest, MarketOrder_MatchesRegardlessOfPrice) {
    MatchingEngine engine("TEST");
    engine.submit(limit_order(1, Side::Sell, 99999, 20)); // an absurdly high ask
    auto result = engine.submit(market_order(2, Side::Buy, 20));

    ASSERT_EQ(result.trades.size(), 1u);
    EXPECT_EQ(result.trades[0].price, 99999);
    EXPECT_EQ(result.resting_quantity, 0u);
}

TEST(MatchingEngineTest, MarketOrder_InsufficientLiquidity_RemainderDropped_NotRested) {
    MatchingEngine engine("TEST");
    engine.submit(limit_order(1, Side::Sell, 10000, 20));
    auto result = engine.submit(market_order(2, Side::Buy, 50)); // only 20 available

    ASSERT_EQ(result.trades.size(), 1u);
    EXPECT_EQ(result.trades[0].quantity, 20u);
    EXPECT_EQ(result.resting_quantity, 0u); // the other 30 is just gone, not resting
    EXPECT_FALSE(engine.book().contains(2));
    EXPECT_EQ(engine.book().order_count(), 0u); // order 1 consumed, order 2 never rested
}

TEST(MatchingEngineTest, MarketOrder_NoLiquidity_NoTradesNoChange) {
    MatchingEngine engine("TEST");
    auto result = engine.submit(market_order(1, Side::Buy, 50));

    EXPECT_TRUE(result.trades.empty());
    EXPECT_EQ(result.resting_quantity, 0u);
    EXPECT_EQ(engine.book().order_count(), 0u);
}

TEST(MatchingEngineTest, IOC_PartialFill_RemainderNotRested) {
    MatchingEngine engine("TEST");
    engine.submit(limit_order(1, Side::Sell, 10000, 20));
    auto result = engine.submit(limit_order(2, Side::Buy, 10000, 50, TimeInForce::IOC));

    ASSERT_EQ(result.trades.size(), 1u);
    EXPECT_EQ(result.trades[0].quantity, 20u);
    EXPECT_EQ(result.resting_quantity, 0u);
    EXPECT_FALSE(engine.book().contains(2));
}

TEST(MatchingEngineTest, IOC_NoCross_NoTradesNothingRests) {
    MatchingEngine engine("TEST");
    engine.submit(limit_order(1, Side::Sell, 10020, 20));
    auto result = engine.submit(limit_order(2, Side::Buy, 10000, 50, TimeInForce::IOC)); // doesn't reach the ask

    EXPECT_TRUE(result.trades.empty());
    EXPECT_FALSE(engine.book().contains(2));
    EXPECT_EQ(engine.book().order_count(), 1u); // only order 1 remains
}

TEST(MatchingEngineTest, FOK_SufficientLiquidity_FullyFills) {
    MatchingEngine engine("TEST");
    engine.submit(limit_order(1, Side::Sell, 10000, 30));
    engine.submit(limit_order(2, Side::Sell, 10005, 20));
    auto result = engine.submit(limit_order(3, Side::Buy, 10005, 50, TimeInForce::FOK));

    EXPECT_FALSE(result.rejected);
    ASSERT_EQ(result.trades.size(), 2u);
    EXPECT_EQ(result.resting_quantity, 0u);
}

TEST(MatchingEngineTest, FOK_InsufficientLiquidity_Rejected_BookUntouched) {
    MatchingEngine engine("TEST");
    engine.submit(limit_order(1, Side::Sell, 10000, 30));
    auto result = engine.submit(limit_order(2, Side::Buy, 10000, 50, TimeInForce::FOK)); // needs 50, only 30 available

    EXPECT_TRUE(result.rejected);
    EXPECT_TRUE(result.trades.empty());
    EXPECT_FALSE(engine.book().contains(2));
    ASSERT_TRUE(engine.book().contains(1));
    EXPECT_EQ(engine.book().get_order(1).quantity, 30u); // untouched
}

TEST(MatchingEngineTest, FOK_ExactlyEnoughLiquidity_Fills) {
    MatchingEngine engine("TEST");
    engine.submit(limit_order(1, Side::Sell, 10000, 50));
    auto result = engine.submit(limit_order(2, Side::Buy, 10000, 50, TimeInForce::FOK));

    EXPECT_FALSE(result.rejected);
    ASSERT_EQ(result.trades.size(), 1u);
    EXPECT_EQ(result.trades[0].quantity, 50u);
}

TEST(MatchingEngineTest, CancelOrder_RemovesRestingOrder) {
    MatchingEngine engine("TEST");
    engine.submit(limit_order(1, Side::Buy, 10000, 50));
    engine.cancel_order(1);

    EXPECT_FALSE(engine.book().contains(1));
}

TEST(MatchingEngineTest, ReplaceOrder_NonCrossingChange_StaysResting) {
    MatchingEngine engine("TEST");
    engine.submit(limit_order(1, Side::Buy, 10000, 50));
    auto result = engine.replace_order(1, 10005, 30);

    EXPECT_TRUE(result.trades.empty());
    ASSERT_TRUE(engine.book().contains(1));
    EXPECT_EQ(engine.book().get_order(1).price, 10005);
    EXPECT_EQ(engine.book().get_order(1).quantity, 30u);
}

TEST(MatchingEngineTest, ReplaceOrder_BecomesMarketable_TriggersMatch) {
    MatchingEngine engine("TEST");
    engine.submit(limit_order(1, Side::Buy, 9990, 50));  // resting, doesn't cross yet
    engine.submit(limit_order(2, Side::Sell, 10000, 50));

    auto result = engine.replace_order(1, 10005, 50); // now crosses order 2

    ASSERT_EQ(result.trades.size(), 1u);
    EXPECT_EQ(result.trades[0].price, 10000); // order 2's (resting) price
    EXPECT_FALSE(engine.book().contains(2));
    EXPECT_FALSE(engine.book().contains(1)); // fully filled, doesn't rest either
}

TEST(MatchingEngineTest, ReplaceOrder_NotFound_Throws) {
    MatchingEngine engine("TEST");
    EXPECT_THROW(engine.replace_order(999, 10000, 10), std::invalid_argument);
}

TEST(MatchingEngineTest, Submit_DuplicateId_Throws) {
    MatchingEngine engine("TEST");
    engine.submit(limit_order(1, Side::Buy, 10000, 10));
    EXPECT_THROW(engine.submit(limit_order(1, Side::Sell, 10010, 5)), std::invalid_argument);
}

TEST(MatchingEngineTest, Submit_ZeroQuantity_Throws) {
    MatchingEngine engine("TEST");
    EXPECT_THROW(engine.submit(limit_order(1, Side::Buy, 10000, 0)), std::invalid_argument);
}

TEST(MatchingEngineTest, Determinism_SameOperationSequence_ProducesIdenticalTradesAndBookState) {
    OrderGenerator::Config config;
    config.random_seed = 99;
    OrderGenerator generator(config);

    MatchingEngine engine_a("A");
    MatchingEngine engine_b("B");
    std::vector<Trade> trades_a, trades_b;

    for (int i = 0; i < 3000; ++i) {
        auto event = generator.next();

        if (event.type == OrderGenerator::EventType::Add) {
            auto result_a = engine_a.submit(limit_order(event.order_id, event.side, event.price, event.quantity));
            auto result_b = engine_b.submit(limit_order(event.order_id, event.side, event.price, event.quantity));
            trades_a.insert(trades_a.end(), result_a.trades.begin(), result_a.trades.end());
            trades_b.insert(trades_b.end(), result_b.trades.begin(), result_b.trades.end());
        } else {
            // A Cancel event can reference an order that already got fully
            // matched away instead of explicitly cancelled -- the generator
            // only tracks Add/Cancel it issued itself, not matching outcomes.
            // Skip cleanly when that happens, on both engines identically.
            const bool present = engine_a.book().contains(event.order_id);
            ASSERT_EQ(present, engine_b.book().contains(event.order_id))
                << "engines diverged on order " << event.order_id;
            if (present) {
                engine_a.cancel_order(event.order_id);
                engine_b.cancel_order(event.order_id);
            }
        }
    }

    ASSERT_EQ(trades_a.size(), trades_b.size());
    for (std::size_t i = 0; i < trades_a.size(); ++i) {
        EXPECT_EQ(trades_a[i].buy_order_id, trades_b[i].buy_order_id);
        EXPECT_EQ(trades_a[i].sell_order_id, trades_b[i].sell_order_id);
        EXPECT_EQ(trades_a[i].buy_account, trades_b[i].buy_account);
        EXPECT_EQ(trades_a[i].sell_account, trades_b[i].sell_account);
        EXPECT_EQ(trades_a[i].price, trades_b[i].price);
        EXPECT_EQ(trades_a[i].quantity, trades_b[i].quantity);
    }

    EXPECT_EQ(engine_a.book().best_bid(), engine_b.book().best_bid());
    EXPECT_EQ(engine_a.book().best_ask(), engine_b.book().best_ask());
    EXPECT_EQ(engine_a.book().total_depth(Side::Buy), engine_b.book().total_depth(Side::Buy));
    EXPECT_EQ(engine_a.book().total_depth(Side::Sell), engine_b.book().total_depth(Side::Sell));
    EXPECT_EQ(engine_a.book().order_count(), engine_b.book().order_count());
}

// --- Accounts ---

TEST(MatchingEngineTest, Trade_CarriesBothAccounts_BuyAggressor) {
    MatchingEngine engine("TEST");
    engine.submit(limit_order_for(7, 1, Side::Sell, 10000, 50));
    auto result = engine.submit(limit_order_for(8, 2, Side::Buy, 10000, 50));

    ASSERT_EQ(result.trades.size(), 1u);
    EXPECT_EQ(result.trades[0].buy_account, 8u);
    EXPECT_EQ(result.trades[0].sell_account, 7u);
    EXPECT_EQ(result.trades[0].aggressor_order_id, 2u);
}

TEST(MatchingEngineTest, Trade_CarriesBothAccounts_SellAggressor) {
    MatchingEngine engine("TEST");
    engine.submit(limit_order_for(7, 1, Side::Buy, 10000, 50));
    auto result = engine.submit(limit_order_for(8, 2, Side::Sell, 10000, 50));

    ASSERT_EQ(result.trades.size(), 1u);
    EXPECT_EQ(result.trades[0].buy_account, 7u);
    EXPECT_EQ(result.trades[0].sell_account, 8u);
}

TEST(MatchingEngineTest, RestingRemainder_KeepsAccount) {
    MatchingEngine engine("TEST");
    engine.submit(limit_order_for(7, 1, Side::Sell, 10000, 30));
    engine.submit(limit_order_for(8, 2, Side::Buy, 10000, 50)); // 20 rests

    ASSERT_TRUE(engine.book().contains(2));
    EXPECT_EQ(engine.book().get_order(2).account, 8u);
    EXPECT_EQ(engine.book().open_quantity(8, Side::Buy), 20u);
    EXPECT_EQ(engine.book().open_quantity(7, Side::Sell), 0u);
}

TEST(MatchingEngineTest, PassiveFill_ReducesRestingAccountsOpenQuantity) {
    MatchingEngine engine("TEST");
    engine.submit(limit_order_for(7, 1, Side::Sell, 10000, 100));
    engine.submit(limit_order_for(8, 2, Side::Buy, 10000, 30));

    EXPECT_EQ(engine.book().open_quantity(7, Side::Sell), 70u);
}

TEST(MatchingEngineTest, ReplaceOrder_KeepsAccount) {
    MatchingEngine engine("TEST");
    engine.submit(limit_order_for(7, 1, Side::Buy, 10000, 50));
    engine.replace_order(1, 9990, 40);

    ASSERT_TRUE(engine.book().contains(1));
    EXPECT_EQ(engine.book().get_order(1).account, 7u);
    EXPECT_EQ(engine.book().open_quantity(7, Side::Buy), 40u);
}

TEST(MatchingEngineTest, ReplaceOrder_BecomesMarketable_TradeCarriesOriginalAccount) {
    MatchingEngine engine("TEST");
    engine.submit(limit_order_for(7, 1, Side::Buy, 9990, 50));
    engine.submit(limit_order_for(8, 2, Side::Sell, 10000, 50));

    auto result = engine.replace_order(1, 10000, 50);
    ASSERT_EQ(result.trades.size(), 1u);
    EXPECT_EQ(result.trades[0].buy_account, 7u);
    EXPECT_EQ(result.trades[0].sell_account, 8u);
}

TEST(MatchingEngineTest, ReplaceOrder_ZeroQuantity_Throws_OriginalStillResting) {
    MatchingEngine engine("TEST");
    engine.submit(limit_order_for(7, 1, Side::Buy, 10000, 50));

    EXPECT_THROW(engine.replace_order(1, 10005, 0), std::invalid_argument);

    ASSERT_TRUE(engine.book().contains(1));
    EXPECT_EQ(engine.book().get_order(1).price, 10000);
    EXPECT_EQ(engine.book().get_order(1).quantity, 50u);
    EXPECT_EQ(engine.book().open_quantity(7, Side::Buy), 50u);
}

TEST(MatchingEngineTest, OpenQuantity_SumsToBookDepth_AfterRandomMatching) {
    // Orders from a few accounts cross and partially fill each other. The
    // per-account counters, summed, must always equal the book's own depth.
    OrderGenerator::Config config;
    config.random_seed = 123;
    OrderGenerator generator(config);
    MatchingEngine engine("TEST");
    constexpr AccountId kAccounts = 4;

    for (int i = 0; i < 3000; ++i) {
        auto event = generator.next();
        if (event.type == OrderGenerator::EventType::Add) {
            const AccountId account = static_cast<AccountId>(event.order_id % kAccounts) + 1;
            engine.submit(limit_order_for(account, event.order_id, event.side, event.price, event.quantity));
        } else if (engine.book().contains(event.order_id)) {
            engine.cancel_order(event.order_id);
        }

        Quantity buy = 0, sell = 0;
        for (AccountId account = 1; account <= kAccounts; ++account) {
            buy += engine.book().open_quantity(account, Side::Buy);
            sell += engine.book().open_quantity(account, Side::Sell);
        }
        ASSERT_EQ(buy, engine.book().total_depth(Side::Buy)) << "event " << i;
        ASSERT_EQ(sell, engine.book().total_depth(Side::Sell)) << "event " << i;
    }
}

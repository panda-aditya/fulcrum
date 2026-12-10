#include "fulcrum/matching_engine.hpp"
#include "fulcrum/order_generator.hpp"

#include <gtest/gtest.h>

#include <limits>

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

TEST(MatchingEngineTest, ReduceOrder_KeepsTimePriority) {
    MatchingEngine engine("TEST");
    engine.submit(limit_order(1, Side::Buy, 10000, 50));
    engine.submit(limit_order(2, Side::Buy, 10000, 50));
    engine.reduce_order(1, 20);

    EXPECT_EQ(engine.book().get_order(1).quantity, 20u);
    EXPECT_EQ(engine.book().get_order(1).seq, 0u); // same sequence number: same place in line
    EXPECT_EQ(engine.book().orders_at(Side::Buy, 10000), (std::vector<OrderId>{1, 2}));
}

TEST(MatchingEngineTest, ReduceOrder_InvalidQuantityOrUnknown_ThrowsAndChangesNothing) {
    MatchingEngine engine("TEST");
    engine.submit(limit_order(1, Side::Buy, 10000, 50));
    EXPECT_THROW(engine.reduce_order(1, 0), std::invalid_argument);
    EXPECT_THROW(engine.reduce_order(1, 50), std::invalid_argument);
    EXPECT_THROW(engine.reduce_order(1, 51), std::invalid_argument);
    EXPECT_THROW(engine.reduce_order(9, 10), std::invalid_argument);
    EXPECT_EQ(engine.book().get_order(1).quantity, 50u);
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

class MatchingEnginePolicyTest : public ::testing::TestWithParam<SelfTradePolicy> {};

INSTANTIATE_TEST_SUITE_P(BothPolicies, MatchingEnginePolicyTest,
                         ::testing::Values(SelfTradePolicy::CancelResting, SelfTradePolicy::CancelAggressor),
                         [](const auto& info) {
                             return info.param == SelfTradePolicy::CancelResting ? "CancelResting"
                                                                                  : "CancelAggressor";
                         });

TEST_P(MatchingEnginePolicyTest, RandomMultiAccountMatching_InvariantsHoldAfterEveryEvent) {
    // Orders from a few accounts cross, partially fill and meet their own
    // resting orders. After every event:
    //   - no trade is ever between an account and itself,
    //   - the book is never left crossed,
    //   - per-account open quantities sum to the book's depth.
    OrderGenerator::Config config;
    config.random_seed = 123;
    OrderGenerator generator(config);
    MatchingEngine engine("TEST", GetParam());
    constexpr AccountId kAccounts = 4;
    std::size_t self_trade_events = 0;

    for (int i = 0; i < 3000; ++i) {
        auto event = generator.next();
        if (event.type == OrderGenerator::EventType::Add) {
            const AccountId account = static_cast<AccountId>(event.order_id % kAccounts) + 1;
            auto result = engine.submit(limit_order_for(account, event.order_id, event.side, event.price, event.quantity));
            for (const auto& trade : result.trades) {
                ASSERT_NE(trade.buy_account, trade.sell_account) << "self-trade at event " << i;
            }
            if (!result.self_trade_cancelled.empty() || result.aggressor_cancelled_quantity > 0) {
                ++self_trade_events;
            }
        } else if (engine.book().contains(event.order_id)) {
            engine.cancel_order(event.order_id);
        }

        if (engine.book().best_bid() && engine.book().best_ask()) {
            ASSERT_LT(*engine.book().best_bid(), *engine.book().best_ask()) << "crossed book at event " << i;
        }

        Quantity buy = 0, sell = 0;
        for (AccountId account = 1; account <= kAccounts; ++account) {
            buy += engine.book().open_quantity(account, Side::Buy);
            sell += engine.book().open_quantity(account, Side::Sell);
        }
        ASSERT_EQ(buy, engine.book().total_depth(Side::Buy)) << "event " << i;
        ASSERT_EQ(sell, engine.book().total_depth(Side::Sell)) << "event " << i;
    }
    EXPECT_GT(self_trade_events, 0u) << "the run never exercised self-trade prevention";
}

TEST_P(MatchingEnginePolicyTest, Determinism_MixedAccounts_IdenticalResults) {
    OrderGenerator::Config config;
    config.random_seed = 321;
    OrderGenerator gen_a(config), gen_b(config);
    MatchingEngine a("A", GetParam()), b("B", GetParam());

    for (int i = 0; i < 2000; ++i) {
        auto ea = gen_a.next();
        auto eb = gen_b.next();
        if (ea.type == OrderGenerator::EventType::Add) {
            const AccountId account = static_cast<AccountId>(ea.order_id % 3) + 1;
            auto ra = a.submit(limit_order_for(account, ea.order_id, ea.side, ea.price, ea.quantity));
            auto rb = b.submit(limit_order_for(account, eb.order_id, eb.side, eb.price, eb.quantity));
            ASSERT_EQ(ra.trades.size(), rb.trades.size());
            for (std::size_t t = 0; t < ra.trades.size(); ++t) {
                EXPECT_EQ(ra.trades[t].seq, rb.trades[t].seq);
                EXPECT_EQ(ra.trades[t].buy_order_id, rb.trades[t].buy_order_id);
                EXPECT_EQ(ra.trades[t].sell_order_id, rb.trades[t].sell_order_id);
                EXPECT_EQ(ra.trades[t].price, rb.trades[t].price);
                EXPECT_EQ(ra.trades[t].quantity, rb.trades[t].quantity);
            }
            ASSERT_EQ(ra.self_trade_cancelled.size(), rb.self_trade_cancelled.size());
            for (std::size_t c = 0; c < ra.self_trade_cancelled.size(); ++c) {
                EXPECT_EQ(ra.self_trade_cancelled[c].order_id, rb.self_trade_cancelled[c].order_id);
                EXPECT_EQ(ra.self_trade_cancelled[c].quantity, rb.self_trade_cancelled[c].quantity);
            }
            EXPECT_EQ(ra.aggressor_cancelled_quantity, rb.aggressor_cancelled_quantity);
            EXPECT_EQ(ra.resting_quantity, rb.resting_quantity);
        } else if (a.book().contains(ea.order_id)) {
            ASSERT_TRUE(b.book().contains(eb.order_id));
            a.cancel_order(ea.order_id);
            b.cancel_order(eb.order_id);
        }
    }
    EXPECT_EQ(a.book().bid_levels(1000), b.book().bid_levels(1000));
    EXPECT_EQ(a.book().ask_levels(1000), b.book().ask_levels(1000));
}

// --- Self-trade prevention: CancelResting (the default) ---

TEST(SelfTradeTest, DefaultPolicy_IsCancelResting) {
    MatchingEngine engine("TEST");
    EXPECT_EQ(engine.self_trade_policy(), SelfTradePolicy::CancelResting);
}

TEST(SelfTradeTest, CancelResting_OwnOrderAtFront_CancelledThenFillsBehindIt) {
    MatchingEngine engine("TEST", SelfTradePolicy::CancelResting);
    engine.submit(limit_order_for(7, 1, Side::Sell, 10000, 30)); // own, at the front
    engine.submit(limit_order_for(8, 2, Side::Sell, 10000, 50)); // someone else, behind it

    auto result = engine.submit(limit_order_for(7, 3, Side::Buy, 10000, 40));

    ASSERT_EQ(result.self_trade_cancelled.size(), 1u);
    EXPECT_EQ(result.self_trade_cancelled[0].order_id, 1u);
    EXPECT_EQ(result.self_trade_cancelled[0].quantity, 30u);
    ASSERT_EQ(result.trades.size(), 1u);
    EXPECT_EQ(result.trades[0].sell_order_id, 2u);
    EXPECT_EQ(result.trades[0].quantity, 40u);
    EXPECT_EQ(result.aggressor_cancelled_quantity, 0u);
    EXPECT_FALSE(engine.book().contains(1));
    EXPECT_EQ(engine.book().open_quantity(7, Side::Sell), 0u);
    EXPECT_EQ(engine.book().open_quantity(8, Side::Sell), 10u);
}

TEST(SelfTradeTest, CancelResting_OwnOrderBehindOther_OnlyReachedIfNeeded) {
    MatchingEngine engine("TEST", SelfTradePolicy::CancelResting);
    engine.submit(limit_order_for(8, 1, Side::Sell, 10000, 50)); // someone else, at the front
    engine.submit(limit_order_for(7, 2, Side::Sell, 10000, 30)); // own, behind it

    // 40 is filled entirely by order 1: the own order is never reached.
    auto small = engine.submit(limit_order_for(7, 3, Side::Buy, 10000, 40));
    EXPECT_TRUE(small.self_trade_cancelled.empty());
    EXPECT_TRUE(engine.book().contains(2));

    // 20 more: 10 from order 1, then the own order is met and cancelled,
    // and the last 10 rest.
    auto more = engine.submit(limit_order_for(7, 4, Side::Buy, 10000, 20));
    ASSERT_EQ(more.trades.size(), 1u);
    EXPECT_EQ(more.trades[0].quantity, 10u);
    ASSERT_EQ(more.self_trade_cancelled.size(), 1u);
    EXPECT_EQ(more.self_trade_cancelled[0].order_id, 2u);
    EXPECT_EQ(more.resting_quantity, 10u);
    EXPECT_EQ(*engine.book().best_bid(), 10000);
    EXPECT_FALSE(engine.book().best_ask().has_value());
}

TEST(SelfTradeTest, CancelResting_OwnOrdersAcrossLevels_AllCancelledOnTheWay) {
    MatchingEngine engine("TEST", SelfTradePolicy::CancelResting);
    engine.submit(limit_order_for(7, 1, Side::Sell, 10000, 10)); // own
    engine.submit(limit_order_for(7, 2, Side::Sell, 10005, 10)); // own
    engine.submit(limit_order_for(8, 3, Side::Sell, 10010, 25)); // other
    engine.submit(limit_order_for(7, 4, Side::Sell, 10015, 10)); // own, beyond what's needed

    auto result = engine.submit(limit_order_for(7, 5, Side::Buy, 10015, 25));

    ASSERT_EQ(result.self_trade_cancelled.size(), 2u);
    EXPECT_EQ(result.self_trade_cancelled[0].order_id, 1u);
    EXPECT_EQ(result.self_trade_cancelled[1].order_id, 2u);
    ASSERT_EQ(result.trades.size(), 1u);
    EXPECT_EQ(result.trades[0].price, 10010);
    EXPECT_TRUE(engine.book().contains(4)); // never reached: the order was filled first
    EXPECT_EQ(result.resting_quantity, 0u);
}

TEST(SelfTradeTest, CancelResting_GtcRemainderRests_BookNotCrossed) {
    MatchingEngine engine("TEST", SelfTradePolicy::CancelResting);
    engine.submit(limit_order_for(7, 1, Side::Sell, 10000, 30)); // own

    auto result = engine.submit(limit_order_for(7, 2, Side::Buy, 10000, 50));

    EXPECT_TRUE(result.trades.empty());
    ASSERT_EQ(result.self_trade_cancelled.size(), 1u);
    EXPECT_EQ(result.resting_quantity, 50u);
    EXPECT_EQ(*engine.book().best_bid(), 10000);
    EXPECT_FALSE(engine.book().best_ask().has_value());
}

TEST(SelfTradeTest, CancelResting_MarketOrder) {
    MatchingEngine engine("TEST", SelfTradePolicy::CancelResting);
    engine.submit(limit_order_for(7, 1, Side::Buy, 10000, 20)); // own
    engine.submit(limit_order_for(8, 2, Side::Buy, 9995, 20));  // other

    MatchingEngine::NewOrderRequest sell{3, 7, Side::Sell, OrderType::Market, 0, 30, TimeInForce::IOC};
    auto result = engine.submit(sell);

    ASSERT_EQ(result.self_trade_cancelled.size(), 1u);
    ASSERT_EQ(result.trades.size(), 1u);
    EXPECT_EQ(result.trades[0].buy_order_id, 2u);
    EXPECT_EQ(result.trades[0].quantity, 20u);
    EXPECT_EQ(result.resting_quantity, 0u); // market orders never rest
}

TEST(SelfTradeTest, CancelResting_Ioc_CancelsOwnAndDropsUnfilled) {
    MatchingEngine engine("TEST", SelfTradePolicy::CancelResting);
    engine.submit(limit_order_for(7, 1, Side::Sell, 10000, 20)); // own

    auto result = engine.submit(limit_order_for(7, 2, Side::Buy, 10000, 20, TimeInForce::IOC));

    EXPECT_TRUE(result.trades.empty());
    EXPECT_EQ(result.self_trade_cancelled.size(), 1u);
    EXPECT_EQ(engine.book().order_count(), 0u);
}

TEST(SelfTradeTest, CancelResting_Fok_PassesOnlyOnOtherAccountsLiquidity) {
    MatchingEngine engine("TEST", SelfTradePolicy::CancelResting);
    engine.submit(limit_order_for(7, 1, Side::Sell, 10000, 30)); // own
    engine.submit(limit_order_for(8, 2, Side::Sell, 10000, 40)); // other

    // 50 needed; 70 rests in total, but only 40 is someone else's.
    auto rejected = engine.submit(limit_order_for(7, 3, Side::Buy, 10000, 50, TimeInForce::FOK));
    EXPECT_TRUE(rejected.rejected);
    EXPECT_TRUE(rejected.self_trade_cancelled.empty());
    EXPECT_TRUE(engine.book().contains(1)); // book untouched: no self-trade cancel happened
    EXPECT_EQ(engine.book().depth_at(Side::Sell, 10000), 70u);

    // 40 is exactly the other account's liquidity: fills, cancelling the own order on the way.
    auto filled = engine.submit(limit_order_for(7, 4, Side::Buy, 10000, 40, TimeInForce::FOK));
    EXPECT_FALSE(filled.rejected);
    ASSERT_EQ(filled.trades.size(), 1u);
    EXPECT_EQ(filled.trades[0].quantity, 40u);
    ASSERT_EQ(filled.self_trade_cancelled.size(), 1u);
    EXPECT_EQ(engine.book().order_count(), 0u);
}

TEST(SelfTradeTest, CancelResting_Replace_IntoOwnOrder_CancelsResting) {
    MatchingEngine engine("TEST", SelfTradePolicy::CancelResting);
    engine.submit(limit_order_for(7, 1, Side::Buy, 9990, 20));
    engine.submit(limit_order_for(7, 2, Side::Sell, 10000, 20));

    auto result = engine.replace_order(1, 10000, 20); // now crosses its own sell

    EXPECT_TRUE(result.trades.empty());
    ASSERT_EQ(result.self_trade_cancelled.size(), 1u);
    EXPECT_EQ(result.self_trade_cancelled[0].order_id, 2u);
    EXPECT_EQ(result.resting_quantity, 20u);
    EXPECT_FALSE(engine.book().contains(2));
}

// --- Self-trade prevention: CancelAggressor ---

TEST(SelfTradeTest, CancelAggressor_OwnOrderAtFront_NothingTradesNothingRests) {
    MatchingEngine engine("TEST", SelfTradePolicy::CancelAggressor);
    engine.submit(limit_order_for(7, 1, Side::Sell, 10000, 30)); // own, at the front
    engine.submit(limit_order_for(8, 2, Side::Sell, 10000, 50)); // other, behind it

    auto result = engine.submit(limit_order_for(7, 3, Side::Buy, 10000, 40));

    EXPECT_TRUE(result.trades.empty());
    EXPECT_TRUE(result.self_trade_cancelled.empty());
    EXPECT_EQ(result.aggressor_cancelled_quantity, 40u);
    EXPECT_EQ(result.resting_quantity, 0u);
    EXPECT_FALSE(engine.book().contains(3));
    EXPECT_EQ(engine.book().get_order(1).quantity, 30u); // resting order untouched
    EXPECT_EQ(engine.book().get_order(2).quantity, 50u);
}

TEST(SelfTradeTest, CancelAggressor_FillsOthersFirst_ThenDropsRemainder_GtcDoesNotRest) {
    MatchingEngine engine("TEST", SelfTradePolicy::CancelAggressor);
    engine.submit(limit_order_for(8, 1, Side::Sell, 10000, 20)); // other
    engine.submit(limit_order_for(7, 2, Side::Sell, 10005, 30)); // own, next level

    auto result = engine.submit(limit_order_for(7, 3, Side::Buy, 10010, 50));

    ASSERT_EQ(result.trades.size(), 1u);
    EXPECT_EQ(result.trades[0].quantity, 20u);
    EXPECT_EQ(result.aggressor_cancelled_quantity, 30u);
    EXPECT_EQ(result.resting_quantity, 0u);
    // A resting 30 @ 10010 would have crossed the account's own 10005 ask.
    EXPECT_FALSE(engine.book().best_bid().has_value());
    EXPECT_EQ(*engine.book().best_ask(), 10005);
}

TEST(SelfTradeTest, CancelAggressor_MarketOrder) {
    MatchingEngine engine("TEST", SelfTradePolicy::CancelAggressor);
    engine.submit(limit_order_for(7, 1, Side::Buy, 10000, 20)); // own

    MatchingEngine::NewOrderRequest sell{2, 7, Side::Sell, OrderType::Market, 0, 30, TimeInForce::IOC};
    auto result = engine.submit(sell);

    EXPECT_TRUE(result.trades.empty());
    EXPECT_EQ(result.aggressor_cancelled_quantity, 30u);
    EXPECT_TRUE(engine.book().contains(1));
}

TEST(SelfTradeTest, CancelAggressor_Fok_RejectedIfOwnOrderComesBeforeEnoughLiquidity) {
    MatchingEngine engine("TEST", SelfTradePolicy::CancelAggressor);
    engine.submit(limit_order_for(8, 1, Side::Sell, 10000, 20)); // other
    engine.submit(limit_order_for(7, 2, Side::Sell, 10000, 30)); // own
    engine.submit(limit_order_for(8, 3, Side::Sell, 10000, 50)); // other, behind the own order

    // 70 of other-account liquidity rests, but matching would stop at the
    // own order after 20, so a 40 FOK can't complete.
    auto rejected = engine.submit(limit_order_for(7, 4, Side::Buy, 10000, 40, TimeInForce::FOK));
    EXPECT_TRUE(rejected.rejected);
    EXPECT_EQ(rejected.aggressor_cancelled_quantity, 0u);
    EXPECT_EQ(engine.book().depth_at(Side::Sell, 10000), 100u); // untouched

    // 20 is reachable before the own order: fills.
    auto filled = engine.submit(limit_order_for(7, 5, Side::Buy, 10000, 20, TimeInForce::FOK));
    EXPECT_FALSE(filled.rejected);
    ASSERT_EQ(filled.trades.size(), 1u);
    EXPECT_EQ(filled.trades[0].sell_order_id, 1u);
    EXPECT_EQ(filled.aggressor_cancelled_quantity, 0u);
}

TEST(SelfTradeTest, NoSelfTrade_DifferentAccounts_TradeNormally) {
    for (auto policy : {SelfTradePolicy::CancelResting, SelfTradePolicy::CancelAggressor}) {
        MatchingEngine engine("TEST", policy);
        engine.submit(limit_order_for(7, 1, Side::Sell, 10000, 30));
        auto result = engine.submit(limit_order_for(8, 2, Side::Buy, 10000, 30));
        EXPECT_EQ(result.trades.size(), 1u);
        EXPECT_TRUE(result.self_trade_cancelled.empty());
        EXPECT_EQ(result.aggressor_cancelled_quantity, 0u);
    }
}

// --- quantity extremes ---

TEST_P(MatchingEnginePolicyTest, Fok_LiquidityAddsUpPastQuantityMax_StillFills) {
    constexpr Quantity kMax = std::numeric_limits<Quantity>::max();
    MatchingEngine engine("TEST", GetParam());
    engine.submit(limit_order_for(1, 1, Side::Sell, 10000, kMax - 1));
    engine.submit(limit_order_for(2, 2, Side::Sell, 10001, 2)); // a running sum would wrap to 0

    auto result = engine.submit(limit_order_for(3, 3, Side::Buy, 10001, kMax, TimeInForce::FOK));
    EXPECT_FALSE(result.rejected);
    ASSERT_EQ(result.trades.size(), 2u);
    EXPECT_EQ(result.trades[0].quantity, kMax - 1);
    EXPECT_EQ(result.trades[1].quantity, 1u);
    EXPECT_EQ(engine.book().depth_at(Side::Sell, 10001), 1u);
}

TEST(MatchingEngineTest, RestingOrderThatWouldOverflowOpenQuantity_RefusedBeforeTrading) {
    constexpr Quantity kMax = std::numeric_limits<Quantity>::max();
    MatchingEngine engine("TEST");
    engine.submit(limit_order_for(7, 1, Side::Buy, 9990, kMax - 1));
    engine.submit(limit_order_for(7, 2, Side::Buy, 9980, 1)); // account 7's open buys are now at the max
    engine.submit(limit_order_for(8, 3, Side::Sell, 10000, 5));

    // Could trade 5 and rest 5, but resting would overflow: refused first.
    EXPECT_THROW(engine.submit(limit_order_for(7, 4, Side::Buy, 10000, 10)), std::overflow_error);
    EXPECT_EQ(engine.book().depth_at(Side::Sell, 10000), 5u);

    // A growing replace is refused before the original is cancelled.
    EXPECT_THROW(engine.replace_order(2, 9980, 2), std::overflow_error);
    ASSERT_TRUE(engine.book().contains(2));
    EXPECT_EQ(engine.book().get_order(2).quantity, 1u);

    // An IOC never rests, so it may still trade.
    auto ioc = engine.submit(limit_order_for(7, 5, Side::Buy, 10000, 10, TimeInForce::IOC));
    ASSERT_EQ(ioc.trades.size(), 1u);
    EXPECT_EQ(ioc.trades[0].quantity, 5u);
}

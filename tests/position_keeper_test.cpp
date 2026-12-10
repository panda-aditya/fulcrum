#include "fulcrum/checked_math.hpp"
#include "fulcrum/matching_engine.hpp"
#include "fulcrum/order_generator.hpp"
#include "fulcrum/position_keeper.hpp"

#include <gtest/gtest.h>

#include <map>

using namespace fulcrum;

namespace {

Trade trade(AccountId buyer, AccountId seller, Price price, Quantity qty) {
    return Trade{0, 1, 2, buyer, seller, 1, price, qty};
}

constexpr std::int64_t kTwoTo60 = std::int64_t{1} << 60;

} // namespace

// --- checked math ---

TEST(CheckedMathTest, AddSubMul_ThrowAtTheEdges) {
    using namespace checked;
    EXPECT_EQ(add(kMax - 1, 1), kMax);
    EXPECT_THROW(add(kMax, 1), std::overflow_error);
    EXPECT_THROW(add(kMin, -1), std::overflow_error);
    EXPECT_EQ(sub(kMin + 1, 1), kMin);
    EXPECT_THROW(sub(kMin, 1), std::overflow_error);
    EXPECT_THROW(sub(0, kMin), std::overflow_error);
    EXPECT_EQ(mul(-1, kMax), -kMax);
    EXPECT_THROW(mul(kMin, -1), std::overflow_error);
    EXPECT_THROW(mul(-1, kMin), std::overflow_error);
    EXPECT_THROW(mul(kTwoTo60, 8), std::overflow_error);
    EXPECT_THROW(mul(kTwoTo60, -9), std::overflow_error);
    EXPECT_EQ(mul(kTwoTo60, -8), kMin);
    EXPECT_THROW(neg(kMin), std::overflow_error);
    EXPECT_THROW(to_signed(static_cast<Quantity>(kMax) + 1), std::overflow_error);
}

TEST(CheckedMathTest, MulDiv_TruncatesTowardZero_BothSigns) {
    using namespace checked;
    EXPECT_EQ(mul_div(302, 1, 3), 100);   // 100.67 -> 100
    EXPECT_EQ(mul_div(-302, 1, 3), -100); // -100.67 -> -100
    EXPECT_EQ(mul_div(302, 2, 3), 201);   // 201.33 -> 201
    EXPECT_EQ(mul_div(-302, 2, 3), -201);
    EXPECT_EQ(mul_div(7, 3, 3), 7);
    EXPECT_EQ(mul_div(7, 0, 3), 0);
}

TEST(CheckedMathTest, MulDiv_DoesNotOverflowWhenResultFits) {
    // 2^62 * 2 would overflow, but 2^62 * 2 / 4 = 2^61 fits.
    EXPECT_EQ(checked::mul_div(std::int64_t{1} << 62, 2, 4), std::int64_t{1} << 61);
    EXPECT_EQ(checked::mul_div(-(std::int64_t{1} << 62), 2, 4), -(std::int64_t{1} << 61));
}

TEST(CheckedMathTest, MulDiv_RejectsBadFraction) {
    EXPECT_THROW(checked::mul_div(10, 4, 3), std::invalid_argument);
    EXPECT_THROW(checked::mul_div(10, -1, 3), std::invalid_argument);
    EXPECT_THROW(checked::mul_div(10, 0, 0), std::invalid_argument);
}

// --- position keeper: hand-worked examples ---

TEST(PositionKeeperTest, UnknownAccount_IsFlatAndZero) {
    PositionKeeper keeper;
    EXPECT_EQ(keeper.position(7), 0);
    EXPECT_EQ(keeper.realized_pnl(7), 0);
    EXPECT_EQ(keeper.unrealized_pnl(7, 10000), 0);
    EXPECT_FALSE(keeper.average_cost(7).has_value());
    EXPECT_TRUE(keeper.accounts().empty());
}

TEST(PositionKeeperTest, Long_OpenAddPartialCloseFullClose) {
    PositionKeeper keeper;
    keeper.apply_fill(7, Side::Buy, 100, 10);  // long 10 @ 100
    keeper.apply_fill(7, Side::Buy, 110, 10);  // long 20, basis 2100, avg 105
    EXPECT_EQ(keeper.position(7), 20);
    EXPECT_EQ(keeper.cost_basis(7), 2100);
    EXPECT_DOUBLE_EQ(*keeper.average_cost(7), 105.0);
    EXPECT_EQ(keeper.unrealized_pnl(7, 120), 20 * 120 - 2100); // 300

    keeper.apply_fill(7, Side::Sell, 120, 5);  // close 5: removes 525, books 600 - 525
    EXPECT_EQ(keeper.position(7), 15);
    EXPECT_EQ(keeper.cost_basis(7), 1575);
    EXPECT_EQ(keeper.realized_pnl(7), 75);
    EXPECT_DOUBLE_EQ(*keeper.average_cost(7), 105.0); // average cost unchanged by a close

    keeper.apply_fill(7, Side::Sell, 100, 15); // close the rest at a loss: 1500 - 1575
    EXPECT_EQ(keeper.position(7), 0);
    EXPECT_EQ(keeper.cost_basis(7), 0);
    EXPECT_EQ(keeper.realized_pnl(7), 0);      // +75, then -75
    EXPECT_FALSE(keeper.average_cost(7).has_value());
}

TEST(PositionKeeperTest, Short_OpenAddPartialCloseFullClose) {
    PositionKeeper keeper;
    keeper.apply_fill(7, Side::Sell, 100, 10); // short 10 @ 100
    keeper.apply_fill(7, Side::Sell, 110, 10); // short 20, basis -2100, avg 105
    EXPECT_EQ(keeper.position(7), -20);
    EXPECT_EQ(keeper.cost_basis(7), -2100);
    EXPECT_DOUBLE_EQ(*keeper.average_cost(7), 105.0);
    EXPECT_EQ(keeper.unrealized_pnl(7, 90), -20 * 90 + 2100); // +300: price fell

    keeper.apply_fill(7, Side::Buy, 90, 5);    // cover 5 @ 90: 75 profit
    EXPECT_EQ(keeper.position(7), -15);
    EXPECT_EQ(keeper.cost_basis(7), -1575);
    EXPECT_EQ(keeper.realized_pnl(7), 75);

    keeper.apply_fill(7, Side::Buy, 115, 15);  // cover the rest @ 115: 150 loss
    EXPECT_EQ(keeper.position(7), 0);
    EXPECT_EQ(keeper.cost_basis(7), 0);
    EXPECT_EQ(keeper.realized_pnl(7), 75 - 150);
}

TEST(PositionKeeperTest, Flip_LongToShortAndBack) {
    PositionKeeper keeper;
    keeper.apply_fill(7, Side::Buy, 100, 10);  // long 10 @ 100
    keeper.apply_fill(7, Side::Sell, 105, 25); // close 10 (+50), open short 15 @ 105
    EXPECT_EQ(keeper.position(7), -15);
    EXPECT_EQ(keeper.cost_basis(7), -15 * 105);
    EXPECT_EQ(keeper.realized_pnl(7), 50);

    keeper.apply_fill(7, Side::Buy, 95, 20);   // cover 15 (+150), open long 5 @ 95
    EXPECT_EQ(keeper.position(7), 5);
    EXPECT_EQ(keeper.cost_basis(7), 5 * 95);
    EXPECT_EQ(keeper.realized_pnl(7), 200);
}

TEST(PositionKeeperTest, PartialClose_TruncationRounds_Long) {
    PositionKeeper keeper;
    keeper.apply_fill(7, Side::Buy, 100, 1);
    keeper.apply_fill(7, Side::Buy, 101, 2);   // long 3, basis 302, avg 100.67
    keeper.apply_fill(7, Side::Sell, 105, 1);  // removes trunc(302/3) = 100
    EXPECT_EQ(keeper.realized_pnl(7), 5);
    EXPECT_EQ(keeper.cost_basis(7), 202);
    // The rounding stays inside the open position, and the total is exact:
    // cash = -(100 + 202) + 105 = -197; at mark 105, -197 + 2*105 = 13.
    EXPECT_EQ(keeper.total_pnl(7, 105), 13);

    keeper.apply_fill(7, Side::Sell, 105, 2);  // flat: the whole remaining basis goes
    EXPECT_EQ(keeper.position(7), 0);
    EXPECT_EQ(keeper.cost_basis(7), 0);
    EXPECT_EQ(keeper.realized_pnl(7), 13);
}

TEST(PositionKeeperTest, PartialClose_TruncationRounds_Short) {
    PositionKeeper keeper;
    keeper.apply_fill(7, Side::Sell, 100, 1);
    keeper.apply_fill(7, Side::Sell, 101, 2);  // short 3, basis -302
    keeper.apply_fill(7, Side::Buy, 95, 1);    // removes trunc(-302/3) = -100
    EXPECT_EQ(keeper.realized_pnl(7), 5);      // -95 - (-100)
    EXPECT_EQ(keeper.cost_basis(7), -202);
    // cash = 100 + 202 - 95 = 207; at mark 95, 207 - 2*95 = 17.
    EXPECT_EQ(keeper.total_pnl(7, 95), 17);
}

TEST(PositionKeeperTest, ApplyTrade_UpdatesBothSides) {
    PositionKeeper keeper;
    keeper.apply(trade(7, 8, 10000, 30));
    EXPECT_EQ(keeper.position(7), 30);
    EXPECT_EQ(keeper.position(8), -30);
    EXPECT_EQ(keeper.cost_basis(7), 300000);
    EXPECT_EQ(keeper.cost_basis(8), -300000);
    EXPECT_EQ(keeper.accounts(), (std::vector<AccountId>{7, 8}));
}

TEST(PositionKeeperTest, ApplyTrade_SameAccountOrZeroQuantity_ThrowsAndChangesNothing) {
    PositionKeeper keeper;
    EXPECT_THROW(keeper.apply(trade(7, 7, 10000, 10)), std::invalid_argument);
    EXPECT_THROW(keeper.apply(trade(7, 8, 10000, 0)), std::invalid_argument);
    EXPECT_THROW(keeper.apply_fill(7, Side::Buy, 10000, 0), std::invalid_argument);
    EXPECT_TRUE(keeper.accounts().empty());
}

TEST(PositionKeeperTest, LargePrices_PartialCloseDoesNotOverflow_Long) {
    PositionKeeper keeper;
    keeper.apply_fill(7, Side::Buy, kTwoTo60, 4);  // basis 2^62
    keeper.apply_fill(7, Side::Sell, kTwoTo60, 2); // removed = 2^62 * 2 / 4, without forming 2^63
    EXPECT_EQ(keeper.position(7), 2);
    EXPECT_EQ(keeper.cost_basis(7), std::int64_t{1} << 61);
    EXPECT_EQ(keeper.realized_pnl(7), 0);
}

TEST(PositionKeeperTest, LargePrices_PartialCloseDoesNotOverflow_Short) {
    PositionKeeper keeper;
    keeper.apply_fill(7, Side::Sell, kTwoTo60, 4); // basis -2^62
    keeper.apply_fill(7, Side::Buy, kTwoTo60, 2);
    EXPECT_EQ(keeper.position(7), -2);
    EXPECT_EQ(keeper.cost_basis(7), -(std::int64_t{1} << 61));
    EXPECT_EQ(keeper.realized_pnl(7), 0);
}

TEST(PositionKeeperTest, Overflow_ThrowsAndLeavesAccountUnchanged) {
    PositionKeeper keeper;
    keeper.apply_fill(7, Side::Buy, kTwoTo60, 4);  // basis 2^62
    EXPECT_THROW(keeper.apply_fill(7, Side::Buy, kTwoTo60, 4), std::overflow_error); // basis would be 2^63
    EXPECT_EQ(keeper.position(7), 4);
    EXPECT_EQ(keeper.cost_basis(7), std::int64_t{1} << 62);

    EXPECT_THROW(keeper.apply_fill(8, Side::Buy, 1, static_cast<Quantity>(checked::kMax) + 1),
                 std::overflow_error);
    EXPECT_EQ(keeper.position(8), 0);
}

TEST(PositionKeeperTest, ApplyTrade_OverflowOnSecondSide_NeitherSideChanges) {
    PositionKeeper keeper;
    keeper.apply_fill(8, Side::Sell, kTwoTo60, 4); // seller already short, basis -2^62
    keeper.apply_fill(8, Side::Sell, kTwoTo60, 3); // basis -7 * 2^60

    // Another 2 short @ 2^60 takes the seller's basis to -9 * 2^60, past
    // int64 min. The buyer alone would be fine.
    EXPECT_THROW(keeper.apply(trade(7, 8, kTwoTo60, 2)), std::overflow_error);
    EXPECT_EQ(keeper.position(7), 0);
    EXPECT_EQ(keeper.cost_basis(7), 0);
    EXPECT_EQ(keeper.position(8), -7);
    EXPECT_EQ(keeper.cost_basis(8), -7 * kTwoTo60);
}

// --- position keeper: properties over real matching ---

TEST(PositionKeeperTest, Property_ExactPnlAndZeroSum_OverRandomMatching) {
    // Trades come from the real matching engine: 6 accounts, 5000 events.
    // After every trade, for every account and several marks:
    //   realized + unrealized == cash + position * mark   (exact)
    // with cash and position tracked independently by the test, and
    // positions summing to zero across accounts.
    OrderGenerator::Config config;
    config.random_seed = 2026;
    config.price_band = 30;
    OrderGenerator generator(config);
    MatchingEngine engine("TEST");
    PositionKeeper keeper;
    constexpr AccountId kAccounts = 6;

    std::map<AccountId, std::int64_t> cash, position;
    std::map<AccountId, std::int64_t> previous_sign;
    std::size_t flips = 0, trades_seen = 0;

    for (int i = 0; i < 5000; ++i) {
        auto event = generator.next();
        if (event.type == OrderGenerator::EventType::Cancel) {
            if (engine.book().contains(event.order_id)) engine.cancel_order(event.order_id);
            continue;
        }
        const AccountId account = static_cast<AccountId>(event.order_id * 7919 % kAccounts) + 1;
        auto result = engine.submit(MatchingEngine::NewOrderRequest{
            event.order_id, account, event.side, OrderType::Limit, event.price, event.quantity, TimeInForce::GTC});

        for (const Trade& t : result.trades) {
            keeper.apply(t);
            ++trades_seen;
            const auto q = static_cast<std::int64_t>(t.quantity);
            position[t.buy_account] += q;
            position[t.sell_account] -= q;
            cash[t.buy_account] -= q * t.price;
            cash[t.sell_account] += q * t.price;

            std::int64_t sum = 0;
            for (AccountId a = 1; a <= kAccounts; ++a) {
                ASSERT_EQ(keeper.position(a), position[a]) << "trade " << trades_seen;
                for (Price mark : {t.price, Price{9900}, Price{10100}}) {
                    ASSERT_EQ(keeper.total_pnl(a, mark), cash[a] + position[a] * mark)
                        << "account " << a << " mark " << mark << " trade " << trades_seen;
                }
                if (position[a] == 0) {
                    ASSERT_EQ(keeper.cost_basis(a), 0) << "flat with leftover basis";
                }
                const std::int64_t sign = (position[a] > 0) - (position[a] < 0);
                if (sign != 0 && previous_sign[a] != 0 && sign != previous_sign[a]) ++flips;
                if (sign != 0) previous_sign[a] = sign;
                sum += keeper.position(a);
            }
            ASSERT_EQ(sum, 0) << "positions don't net to zero";
        }
    }
    EXPECT_GT(trades_seen, 500u);
    EXPECT_GT(flips, 0u) << "the run never flipped a position through zero";
}

TEST(PositionKeeperTest, PositionAtInt64Min_Refused_SoEveryPositionCanBeReduced) {
    PositionKeeper keeper;
    keeper.apply_fill(7, Side::Sell, 0, static_cast<Quantity>(checked::kMax)); // short INT64_MAX
    EXPECT_THROW(keeper.apply_fill(7, Side::Sell, 0, 1), std::overflow_error);
    EXPECT_EQ(keeper.position(7), -checked::kMax); // unchanged

    keeper.apply_fill(7, Side::Buy, 0, 1); // covering one unit works
    EXPECT_EQ(keeper.position(7), -checked::kMax + 1);
}

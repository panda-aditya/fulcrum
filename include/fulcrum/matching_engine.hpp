#pragma once

#include "fulcrum/order_book.hpp"
#include "fulcrum/trade.hpp"

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace fulcrum {

// Wraps an OrderBook with actual order-matching logic: an incoming order
// that crosses the book executes immediately against resting liquidity in
// price-time priority; whatever's left over rests on the book, or is
// dropped, depending on order type and time-in-force.
//
// Self-trade prevention: an order never trades against a resting order
// from its own account. What happens instead is set per engine by
// SelfTradePolicy (see types.hpp), and reported in NewOrderResult.
class MatchingEngine {
public:
    explicit MatchingEngine(std::string symbol,
                            SelfTradePolicy self_trade_policy = SelfTradePolicy::CancelResting);

    struct NewOrderRequest {
        OrderId id;
        AccountId account;           // owner; carried onto the book and into every trade
        Side side;
        OrderType type;             // Limit or Market
        Price price;                 // ignored for Market orders
        Quantity quantity;
        TimeInForce time_in_force = TimeInForce::GTC;
    };

    // A resting order removed by self-trade prevention, and how much of it
    // was still resting when it was removed.
    struct SelfTradeCancel {
        OrderId order_id;
        Quantity quantity;
    };

    struct NewOrderResult {
        std::vector<Trade> trades;
        Quantity resting_quantity = 0;  // > 0 only if some quantity ended up on the book
        bool rejected = false;          // true only for an FOK that couldn't be fully filled — nothing happened
        // CancelResting: own resting orders cancelled instead of traded, in the order they were met.
        std::vector<SelfTradeCancel> self_trade_cancelled;
        // CancelAggressor: incoming quantity dropped because the next match was against its own account.
        Quantity aggressor_cancelled_quantity = 0;
    };

    // Submits a new order. Throws std::invalid_argument for a duplicate
    // id or zero quantity — the same malformed-input checks OrderBook
    // applies. An FOK that can't be fully filled is NOT an exception: it's
    // a normal, expected outcome, reported via `rejected` in the result.
    NewOrderResult submit(const NewOrderRequest& request);

    // Cancels a resting order. Throws std::invalid_argument if not found.
    void cancel_order(OrderId id);

    // Partial cancel: cuts a resting order to `new_quantity` and keeps its
    // place in the queue. It can't trade, since price is unchanged and the
    // order was already resting. Throws std::invalid_argument if `id` isn't
    // resting or `new_quantity` isn't in [1, current quantity); nothing
    // changes then.
    void reduce_order(OrderId id, Quantity new_quantity);

    // Cancels the existing resting order and resubmits it at the new
    // price/quantity as a fresh GTC limit order for the same account — so
    // a replace that becomes marketable executes immediately, exactly like
    // any other new order would, rather than silently resting at a crossed
    // price. Throws std::invalid_argument if `id` isn't currently resting
    // or `new_quantity` is zero; in both cases nothing changes.
    NewOrderResult replace_order(OrderId id, Price new_price, Quantity new_quantity);

    const OrderBook& book() const { return book_; }
    SelfTradePolicy self_trade_policy() const { return self_trade_policy_; }

private:
    OrderBook book_;
    SelfTradePolicy self_trade_policy_;
    SequenceNumber next_trade_seq_ = 0;

    struct MatchOutcome {
        std::vector<Trade> trades;
        Quantity remaining = 0;
        std::vector<SelfTradeCancel> self_trade_cancelled;
        bool stopped_by_self_trade = false; // CancelAggressor hit an own order
    };

    // Must agree exactly with match_against_book about which liquidity an
    // order can reach: own-account orders never count, and under
    // CancelAggressor counting stops at the first own order in priority.
    bool can_fully_fill(AccountId account, Side side, std::optional<Price> limit_price, Quantity quantity) const;
    MatchOutcome match_against_book(
        OrderId id, AccountId account, Side side, std::optional<Price> limit_price, Quantity quantity);
};

} // namespace fulcrum

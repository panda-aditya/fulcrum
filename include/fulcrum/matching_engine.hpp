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
// Deliberately out of scope here: self-trade prevention (an order is not
// checked or blocked from matching against another resting order from the
// same participant). Real venues have this; it's a reasonable later
// extension, not a Phase 2 correctness requirement.
class MatchingEngine {
public:
    explicit MatchingEngine(std::string symbol);

    struct NewOrderRequest {
        OrderId id;
        AccountId account;           // owner; carried onto the book and into every trade
        Side side;
        OrderType type;             // Limit or Market
        Price price;                 // ignored for Market orders
        Quantity quantity;
        TimeInForce time_in_force = TimeInForce::GTC;
    };

    struct NewOrderResult {
        std::vector<Trade> trades;
        Quantity resting_quantity;  // > 0 only if some quantity ended up on the book
        bool rejected;                // true only for an FOK that couldn't be fully filled — nothing happened
    };

    // Submits a new order. Throws std::invalid_argument for a duplicate
    // id or zero quantity — the same malformed-input checks OrderBook
    // applies. An FOK that can't be fully filled is NOT an exception: it's
    // a normal, expected outcome, reported via `rejected` in the result.
    NewOrderResult submit(const NewOrderRequest& request);

    // Cancels a resting order. Throws std::invalid_argument if not found.
    void cancel_order(OrderId id);

    // Cancels the existing resting order and resubmits it at the new
    // price/quantity as a fresh GTC limit order for the same account — so
    // a replace that becomes marketable executes immediately, exactly like
    // any other new order would, rather than silently resting at a crossed
    // price. Throws std::invalid_argument if `id` isn't currently resting
    // or `new_quantity` is zero; in both cases nothing changes.
    NewOrderResult replace_order(OrderId id, Price new_price, Quantity new_quantity);

    const OrderBook& book() const { return book_; }

private:
    OrderBook book_;
    SequenceNumber next_trade_seq_ = 0;

    bool can_fully_fill(Side side, std::optional<Price> limit_price, Quantity quantity) const;
    std::pair<std::vector<Trade>, Quantity> match_against_book(
        OrderId id, AccountId account, Side side, std::optional<Price> limit_price, Quantity quantity);
};

} // namespace fulcrum

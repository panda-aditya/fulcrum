#include "fulcrum/matching_engine.hpp"

#include <algorithm>
#include <stdexcept>

namespace fulcrum {

namespace {

bool crosses(Side side, std::optional<Price> limit_price, Price resting_price) {
    if (!limit_price) return true; // market order: any price will do
    return (side == Side::Buy) ? (*limit_price >= resting_price) : (*limit_price <= resting_price);
}

} // namespace

MatchingEngine::MatchingEngine(std::string symbol, SelfTradePolicy self_trade_policy)
    : book_(std::move(symbol)), self_trade_policy_(self_trade_policy) {}

MatchingEngine::NewOrderResult MatchingEngine::submit(const NewOrderRequest& request) {
    if (request.quantity == 0) {
        throw std::invalid_argument("MatchingEngine::submit: quantity must be positive");
    }
    if (book_.contains(request.id)) {
        throw std::invalid_argument("MatchingEngine::submit: duplicate order id");
    }

    // An order that may rest is refused before it trades, rather than
    // failing in add_order after its fills have already happened.
    if (request.type == OrderType::Limit && request.time_in_force == TimeInForce::GTC &&
        !book_.open_quantity_fits(request.account, request.side, request.quantity)) {
        throw std::overflow_error("MatchingEngine::submit: account open quantity would overflow");
    }

    const std::optional<Price> limit_price =
        (request.type == OrderType::Limit) ? std::optional<Price>(request.price) : std::nullopt;

    // Checked before anything happens, so a failed FOK leaves the book
    // untouched: no trades and no self-trade cancels either.
    if (request.time_in_force == TimeInForce::FOK &&
        !can_fully_fill(request.account, request.side, limit_price, request.quantity)) {
        NewOrderResult rejected;
        rejected.rejected = true;
        return rejected;
    }

    MatchOutcome outcome =
        match_against_book(request.id, request.account, request.side, limit_price, request.quantity);

    NewOrderResult result;
    result.trades = std::move(outcome.trades);
    result.self_trade_cancelled = std::move(outcome.self_trade_cancelled);

    if (outcome.stopped_by_self_trade) {
        // CancelAggressor: the remainder is dropped whatever the order type
        // or time-in-force. Resting it would cross the account's own order.
        result.aggressor_cancelled_quantity = outcome.remaining;
        return result;
    }

    // Market orders never rest — there's no price to rest at, regardless
    // of what time-in-force was requested for them.
    const bool should_rest =
        request.type == OrderType::Limit &&
        request.time_in_force == TimeInForce::GTC &&
        outcome.remaining > 0;

    if (should_rest) {
        book_.add_order(request.id, request.account, request.side, request.price, outcome.remaining);
        result.resting_quantity = outcome.remaining;
    }

    return result;
}

void MatchingEngine::cancel_order(OrderId id) {
    book_.cancel_order(id);
}

void MatchingEngine::reduce_order(OrderId id, Quantity new_quantity) {
    const Order& existing = book_.get_order(id); // throws if not found
    if (new_quantity == 0 || new_quantity >= existing.quantity) {
        throw std::invalid_argument("MatchingEngine::reduce_order: new quantity must be in [1, current quantity)");
    }
    // Same price and a smaller quantity: OrderBook keeps time priority.
    book_.modify_order(id, existing.price, new_quantity);
}

MatchingEngine::NewOrderResult MatchingEngine::replace_order(OrderId id, Price new_price, Quantity new_quantity) {
    const Order existing = book_.get_order(id); // throws if not found
    // Validate before cancelling: once the original is gone, a submit that
    // throws would lose it.
    if (new_quantity == 0) {
        throw std::invalid_argument("MatchingEngine::replace_order: quantity must be positive");
    }
    if (!book_.open_quantity_fits(existing.account, existing.side, new_quantity, existing.quantity)) {
        throw std::overflow_error("MatchingEngine::replace_order: account open quantity would overflow");
    }
    book_.cancel_order(id);

    NewOrderRequest request{id, existing.account, existing.side, OrderType::Limit,
                            new_price, new_quantity, TimeInForce::GTC};
    return submit(request);
}

bool MatchingEngine::can_fully_fill(AccountId account, Side side, std::optional<Price> limit_price,
                                    Quantity quantity) const {
    const Side opposite = (side == Side::Buy) ? Side::Sell : Side::Buy;

    // Walks orders one by one, in the same price-time priority that
    // match_against_book uses, because own-account orders must be skipped
    // (CancelResting) or must end the walk (CancelAggressor). It stops as
    // soon as the answer is known, so its cost depends on the orders it
    // would actually meet, not on the size of the book.
    Quantity needed = quantity;
    bool fillable = false;
    book_.for_each_order(opposite, [&](const Order& resting) {
        if (!crosses(side, limit_price, resting.price)) return false; // best-first: nothing after this crosses
        if (resting.account == account) {
            // CancelAggressor: matching would stop here, before reaching
            // `quantity`. Otherwise it would be cancelled and contributes
            // nothing. Same test as match_against_book.
            return self_trade_policy_ != SelfTradePolicy::CancelAggressor;
        }
        if (resting.quantity >= needed) {
            fillable = true;
            return false;
        }
        needed -= resting.quantity;
        return true;
    });
    return fillable;
}

MatchingEngine::MatchOutcome MatchingEngine::match_against_book(
    OrderId id, AccountId account, Side side, std::optional<Price> limit_price, Quantity quantity) {

    MatchOutcome outcome;
    const Side opposite = (side == Side::Buy) ? Side::Sell : Side::Buy;

    while (quantity > 0) {
        const std::optional<Price> best = (opposite == Side::Buy) ? book_.best_bid() : book_.best_ask();
        if (!best) break;
        if (!crosses(side, limit_price, *best)) break;

        const std::optional<OrderId> resting_id = book_.front_at(opposite, *best);
        // Guaranteed non-nullopt: `best` was just read from the book, and
        // nothing else runs between that read and this one.
        const Order resting = book_.get_order(*resting_id);

        if (resting.account == account) {
            if (self_trade_policy_ == SelfTradePolicy::CancelAggressor) {
                outcome.stopped_by_self_trade = true;
                break;
            }
            outcome.self_trade_cancelled.push_back(SelfTradeCancel{resting.id, resting.quantity});
            book_.cancel_order(resting.id);
            continue;
        }

        const Quantity fill_qty = std::min(quantity, resting.quantity);

        outcome.trades.push_back(Trade{
            next_trade_seq_++,
            side == Side::Buy ? id : *resting_id,
            side == Side::Buy ? *resting_id : id,
            side == Side::Buy ? account : resting.account,
            side == Side::Buy ? resting.account : account,
            id,
            resting.price,
            fill_qty,
        });

        book_.reduce_quantity(*resting_id, fill_qty);
        quantity -= fill_qty;
    }

    outcome.remaining = quantity;
    return outcome;
}

} // namespace fulcrum

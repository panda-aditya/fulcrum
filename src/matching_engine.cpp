#include "fulcrum/matching_engine.hpp"

#include <algorithm>
#include <limits>
#include <stdexcept>

namespace fulcrum {

MatchingEngine::MatchingEngine(std::string symbol) : book_(std::move(symbol)) {}

MatchingEngine::NewOrderResult MatchingEngine::submit(const NewOrderRequest& request) {
    if (request.quantity == 0) {
        throw std::invalid_argument("MatchingEngine::submit: quantity must be positive");
    }
    if (book_.contains(request.id)) {
        throw std::invalid_argument("MatchingEngine::submit: duplicate order id");
    }

    const std::optional<Price> limit_price =
        (request.type == OrderType::Limit) ? std::optional<Price>(request.price) : std::nullopt;

    if (request.time_in_force == TimeInForce::FOK &&
        !can_fully_fill(request.side, limit_price, request.quantity)) {
        return NewOrderResult{{}, 0, /*rejected=*/true};
    }

    auto [trades, remaining] =
        match_against_book(request.id, request.account, request.side, limit_price, request.quantity);

    // Market orders never rest — there's no price to rest at, regardless
    // of what time-in-force was requested for them.
    const bool should_rest =
        request.type == OrderType::Limit &&
        request.time_in_force == TimeInForce::GTC &&
        remaining > 0;

    if (should_rest) {
        book_.add_order(request.id, request.account, request.side, request.price, remaining);
    }

    return NewOrderResult{std::move(trades), should_rest ? remaining : 0, /*rejected=*/false};
}

void MatchingEngine::cancel_order(OrderId id) {
    book_.cancel_order(id);
}

MatchingEngine::NewOrderResult MatchingEngine::replace_order(OrderId id, Price new_price, Quantity new_quantity) {
    const Order existing = book_.get_order(id); // throws if not found
    // Validate before cancelling: once the original is gone, a submit that
    // throws would lose it.
    if (new_quantity == 0) {
        throw std::invalid_argument("MatchingEngine::replace_order: quantity must be positive");
    }
    book_.cancel_order(id);

    NewOrderRequest request{id, existing.account, existing.side, OrderType::Limit,
                            new_price, new_quantity, TimeInForce::GTC};
    return submit(request);
}

bool MatchingEngine::can_fully_fill(Side side, std::optional<Price> limit_price, Quantity quantity) const {
    const Side opposite = (side == Side::Buy) ? Side::Sell : Side::Buy;
    const auto levels = (opposite == Side::Buy)
        ? book_.bid_levels(std::numeric_limits<std::size_t>::max())
        : book_.ask_levels(std::numeric_limits<std::size_t>::max());

    Quantity available = 0;
    for (const auto& [price, qty] : levels) {
        if (limit_price) {
            const bool crosses = (side == Side::Buy) ? (*limit_price >= price) : (*limit_price <= price);
            if (!crosses) break; // levels are best-first; nothing after this crosses either
        }
        available += qty;
        if (available >= quantity) return true;
    }
    return available >= quantity;
}

std::pair<std::vector<Trade>, Quantity> MatchingEngine::match_against_book(
    OrderId id, AccountId account, Side side, std::optional<Price> limit_price, Quantity quantity) {

    std::vector<Trade> trades;
    const Side opposite = (side == Side::Buy) ? Side::Sell : Side::Buy;

    while (quantity > 0) {
        const std::optional<Price> best = (opposite == Side::Buy) ? book_.best_bid() : book_.best_ask();
        if (!best) break;

        if (limit_price) {
            const bool crosses = (side == Side::Buy) ? (*limit_price >= *best) : (*limit_price <= *best);
            if (!crosses) break;
        }

        const std::optional<OrderId> resting_id = book_.front_at(opposite, *best);
        // Guaranteed non-nullopt: `best` was just read from the book, and
        // nothing else runs between that read and this one.
        const Order resting = book_.get_order(*resting_id);

        const Quantity fill_qty = std::min(quantity, resting.quantity);

        trades.push_back(Trade{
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

    return {trades, quantity};
}

} // namespace fulcrum

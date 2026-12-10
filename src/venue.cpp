#include "fulcrum/venue.hpp"

#include "fulcrum/checked_math.hpp"

#include <algorithm>
#include <stdexcept>

namespace fulcrum {

namespace {

// Partial closes in PositionKeeper compute r × c with |r| < |P| and
// c <= |P|, so positions are kept below 2^31 to keep that within int64.
constexpr std::int64_t kMaxPositionLimit = std::int64_t{1} << 31;

} // namespace

const char* to_string(Venue::Status status) {
    switch (status) {
        case Venue::Status::Accepted:     return "Accepted";
        case Venue::Status::Rejected:     return "Rejected";
        case Venue::Status::FokUnfilled:  return "FokUnfilled";
        case Venue::Status::NotOwner:     return "NotOwner";
        case Venue::Status::UnknownOrder: return "UnknownOrder";
        case Venue::Status::Halted:       return "Halted";
    }
    return "Unknown";
}

Venue::Venue(std::string symbol, VenueConfig config)
    : config_(config), engine_(std::move(symbol), config.self_trade_policy) {
    if (config_.max_abs_price <= 0 || config_.max_abs_price > checked::kMax / 4) {
        throw std::invalid_argument("Venue: max_abs_price must be in (0, int64 max / 4]");
    }
    if (!config_.reference_seed) {
        throw std::invalid_argument("Venue: reference_seed is required");
    }
    if (!price_in_range(*config_.reference_seed)) {
        throw std::invalid_argument("Venue: reference_seed must be within ±max_abs_price");
    }
}

void Venue::register_account(AccountId account, const RiskLimits& limits) {
    // Position limits bound |position|, so they also bound the cost basis,
    // a close's proceeds and mark-to-market value: each is at most
    // max_position × max_abs_price. Keeping that under int64 max / 4
    // leaves room for unrealized = position × mark − cost_basis and for
    // realized P&L to accumulate.
    const std::int64_t max_position = std::max(limits.max_long, limits.max_short);
    if (max_position > kMaxPositionLimit ||
        (max_position > 0 && max_position > (checked::kMax / 4) / config_.max_abs_price)) {
        throw std::invalid_argument(
            "Venue::register_account: position limits too large for this venue's max_abs_price");
    }
    risk_.register_account(account, limits); // validates positivity and duplicates
}

Venue::Result Venue::submit(const NewOrder& order, Timestamp now) {
    if (order.quantity == 0) {
        throw std::invalid_argument("Venue::submit: quantity must be positive");
    }
    if (engine_.book().contains(order.id)) {
        throw std::invalid_argument("Venue::submit: order id is already resting");
    }
    advance_clock(now);

    Result result;
    if (halted_) {
        result.status = Status::Halted;
        return result;
    }
    if (order.type == OrderType::Limit && !price_in_range(order.price)) {
        result.status = Status::Rejected;
        result.reject_reason = RejectReason::PriceOutOfRange;
        return result;
    }

    const RiskEngine::Snapshot snapshot = snapshot_for(order.account, std::nullopt);
    RiskEngine::Order risk_order{order.account, order.side, order.type, order.price, order.quantity};

    // A market order is checked by risk at the price it will actually be
    // sent at: the band edge, clamped to the venue's price range. If the
    // edge can't be computed (unknown account, or it overflows), it goes
    // to risk as a market order and risk rejects it in its usual order.
    std::optional<Price> protection;
    if (order.type == OrderType::Market && risk_.is_registered(order.account)) {
        try {
            protection = risk_.market_protection_price(order.account, order.side, snapshot.reference);
        } catch (const std::overflow_error&) {
            protection.reset();
        }
        if (protection) {
            protection = std::clamp(*protection, checked::neg(config_.max_abs_price), config_.max_abs_price);
            risk_order.type = OrderType::Limit;
            risk_order.price = *protection;
        }
    }

    if (auto reason = risk_.check(risk_order, now, snapshot)) {
        result.status = Status::Rejected;
        result.reject_reason = reason;
        return result;
    }

    MatchingEngine::NewOrderRequest request{
        order.id, order.account, order.side, OrderType::Limit, order.price, order.quantity, order.time_in_force};
    if (order.type == OrderType::Market) {
        // Risk passed, so the protection price was computed above.
        request.price = *protection;
        request.time_in_force =
            (order.time_in_force == TimeInForce::FOK) ? TimeInForce::FOK : TimeInForce::IOC;
    }

    MatchingEngine::NewOrderResult engine_result = engine_.submit(request);
    if (engine_result.rejected) {
        result.status = Status::FokUnfilled;
        return result;
    }
    record(result, std::move(engine_result));
    return result;
}

Venue::Result Venue::cancel(OrderId id, AccountId account, Timestamp now) {
    advance_clock(now);
    Result result;
    if (halted_) {
        result.status = Status::Halted;
        return result;
    }
    if (!engine_.book().contains(id)) {
        result.status = Status::UnknownOrder;
        return result;
    }
    if (engine_.book().get_order(id).account != account) {
        result.status = Status::NotOwner;
        return result;
    }
    engine_.cancel_order(id);
    return result;
}

Venue::Result Venue::reduce(OrderId id, AccountId account, Quantity new_quantity, Timestamp now) {
    if (new_quantity == 0) {
        throw std::invalid_argument("Venue::reduce: quantity must be positive");
    }
    const bool owned = engine_.book().contains(id) && engine_.book().get_order(id).account == account;
    // Malformed input throws before the clock moves, so nothing changes.
    if (owned && new_quantity >= engine_.book().get_order(id).quantity) {
        throw std::invalid_argument("Venue::reduce: quantity must be below the remaining quantity");
    }
    advance_clock(now);
    Result result;
    if (halted_) {
        result.status = Status::Halted;
        return result;
    }
    if (!engine_.book().contains(id)) {
        result.status = Status::UnknownOrder;
        return result;
    }
    if (!owned) {
        result.status = Status::NotOwner;
        return result;
    }
    engine_.reduce_order(id, new_quantity);
    result.resting_quantity = new_quantity;
    return result;
}

Venue::Result Venue::replace(OrderId id, AccountId account, Price new_price, Quantity new_quantity,
                             Timestamp now) {
    if (new_quantity == 0) {
        throw std::invalid_argument("Venue::replace: quantity must be positive");
    }
    advance_clock(now);

    Result result;
    if (halted_) {
        result.status = Status::Halted;
        return result;
    }
    if (!engine_.book().contains(id)) {
        result.status = Status::UnknownOrder;
        return result;
    }
    const Order existing = engine_.book().get_order(id);
    if (existing.account != account) {
        result.status = Status::NotOwner;
        return result;
    }
    if (!price_in_range(new_price)) {
        result.status = Status::Rejected;
        result.reject_reason = RejectReason::PriceOutOfRange;
        return result;
    }

    const RiskEngine::Snapshot snapshot = snapshot_for(account, id);
    const RiskEngine::Order risk_order{account, existing.side, OrderType::Limit, new_price, new_quantity};
    if (auto reason = risk_.check(risk_order, now, snapshot)) {
        result.status = Status::Rejected;
        result.reject_reason = reason;
        return result; // the original order is untouched
    }

    record(result, engine_.replace_order(id, new_price, new_quantity));
    return result;
}

Price Venue::reference_price() const {
    if (last_trade_price_) return *last_trade_price_;
    const auto bid = engine_.book().best_bid();
    const auto ask = engine_.book().best_ask();
    if (bid && ask) {
        // Integer mid, rounded down. Prices are within ±max_abs_price
        // (<= int64 max / 4), so ask − bid can't overflow.
        return *bid + (*ask - *bid) / 2;
    }
    return *config_.reference_seed;
}

void Venue::advance_clock(Timestamp now) {
    if (now < 0) {
        throw std::invalid_argument("Venue: negative timestamp");
    }
    if (last_timestamp_ && now < *last_timestamp_) {
        throw std::invalid_argument("Venue: timestamp went backwards");
    }
    last_timestamp_ = now;
}

bool Venue::price_in_range(Price price) const {
    return price >= -config_.max_abs_price && price <= config_.max_abs_price;
}

RiskEngine::Snapshot Venue::snapshot_for(AccountId account, std::optional<OrderId> replacing) const {
    const OrderBook& book = engine_.book();
    RiskEngine::Snapshot snapshot;
    snapshot.position = positions_.position(account);
    snapshot.open_buy = book.open_quantity(account, Side::Buy);
    snapshot.open_sell = book.open_quantity(account, Side::Sell);
    if (replacing) {
        // The order being replaced is cancelled before the new one goes in,
        // so its remaining quantity isn't part of the new worst case.
        const Order& old = book.get_order(*replacing);
        (old.side == Side::Buy ? snapshot.open_buy : snapshot.open_sell) -= old.quantity;
    }
    snapshot.reference = reference_price();
    snapshot.best_bid = book.best_bid();
    snapshot.best_ask = book.best_ask();
    return snapshot;
}

void Venue::record(Result& result, MatchingEngine::NewOrderResult&& engine_result) {
    result.status = Status::Accepted;
    result.trades = std::move(engine_result.trades);
    result.resting_quantity = engine_result.resting_quantity;
    result.self_trade_cancelled = std::move(engine_result.self_trade_cancelled);
    result.aggressor_cancelled_quantity = engine_result.aggressor_cancelled_quantity;

    if (!result.trades.empty()) last_trade_price_ = result.trades.back().price;

    for (const Trade& trade : result.trades) {
        try {
            positions_.apply(trade);
        } catch (const std::overflow_error&) {
            // Fail-stop: the book has executed these trades but the ledger
            // can't hold them. Report what executed and refuse everything
            // from here on rather than run with incomplete positions.
            halted_ = true;
            result.status = Status::Halted;
            return;
        }
    }

    if (!result.trades.empty()) check_loss_limits(result);
}

void Venue::check_loss_limits(Result& result) {
    // The mark is the last trade price, which may have just moved every
    // open position, so every account with fills is revalued — not only
    // the ones that traded. std::map order: ascending account id.
    const Price mark = *last_trade_price_;
    for (AccountId account : positions_.accounts()) {
        if (!risk_.is_registered(account) || risk_.kill_switch_engaged(account)) continue;
        std::int64_t pnl = 0;
        try {
            pnl = positions_.total_pnl(account, mark);
        } catch (const std::overflow_error&) {
            halted_ = true;
            result.status = Status::Halted;
            return;
        }
        if (pnl <= -risk_.limits(account).max_loss) {
            risk_.engage_kill_switch(account);
            result.killed_accounts.push_back(account);
            for (OrderId id : cancel_all_of(account)) result.kill_cancelled.push_back(id);
        }
    }
}

std::vector<OrderId> Venue::cancel_all_of(AccountId account) {
    std::vector<OrderId> ids = engine_.book().orders_of(account); // arrival order
    for (OrderId id : ids) engine_.cancel_order(id);
    return ids;
}

std::vector<OrderId> Venue::engage_kill_switch(AccountId account) {
    risk_.engage_kill_switch(account); // throws if unregistered
    return cancel_all_of(account);
}

void Venue::disengage_kill_switch(AccountId account) {
    risk_.disengage_kill_switch(account);
}

std::vector<OrderId> Venue::engage_global_kill_switch() {
    risk_.engage_global_kill_switch();
    std::vector<OrderId> ids;
    for (const Order& order : engine_.book().resting_orders()) ids.push_back(order.id); // arrival order
    for (OrderId id : ids) engine_.cancel_order(id);
    return ids;
}

void Venue::disengage_global_kill_switch() {
    risk_.disengage_global_kill_switch();
}

} // namespace fulcrum

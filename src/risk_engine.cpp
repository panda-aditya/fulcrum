#include "fulcrum/risk_engine.hpp"

#include "fulcrum/checked_math.hpp"

#include <algorithm>
#include <stdexcept>

namespace fulcrum {

namespace {

std::int64_t checked_abs(std::int64_t v) {
    return v < 0 ? checked::neg(v) : v;
}

} // namespace

const char* to_string(RejectReason reason) {
    switch (reason) {
        case RejectReason::PriceOutOfRange:  return "PriceOutOfRange";
        case RejectReason::UnknownAccount:   return "UnknownAccount";
        case RejectReason::KillSwitch:       return "KillSwitch";
        case RejectReason::RateLimited:      return "RateLimited";
        case RejectReason::OrderQuantity:    return "OrderQuantity";
        case RejectReason::NoReferencePrice: return "NoReferencePrice";
        case RejectReason::PriceBand:        return "PriceBand";
        case RejectReason::OrderNotional:    return "OrderNotional";
        case RejectReason::PositionLimit:    return "PositionLimit";
    }
    return "Unknown";
}

void RiskEngine::register_account(AccountId account, const RiskLimits& limits) {
    if (accounts_.count(account) != 0) {
        throw std::invalid_argument("RiskEngine::register_account: account already registered");
    }
    const bool valid =
        limits.max_order_quantity > 0 &&
        limits.max_order_quantity <= static_cast<Quantity>(checked::kMax) &&
        limits.max_order_notional > 0 &&
        limits.max_long > 0 &&
        limits.max_short > 0 &&
        limits.price_band_ticks > 0 &&
        limits.max_orders_per_window > 0 &&
        limits.rate_window > 0 &&
        limits.max_loss > 0;
    if (!valid) {
        throw std::invalid_argument("RiskEngine::register_account: every limit must be positive");
    }
    accounts_.emplace(account, AccountState{limits, false, {}});
}

bool RiskEngine::is_registered(AccountId account) const {
    return accounts_.count(account) != 0;
}

const RiskLimits& RiskEngine::limits(AccountId account) const {
    return state(account).limits;
}

RiskEngine::AccountState& RiskEngine::state(AccountId account) {
    auto it = accounts_.find(account);
    if (it == accounts_.end()) throw std::invalid_argument("RiskEngine: account not registered");
    return it->second;
}

const RiskEngine::AccountState& RiskEngine::state(AccountId account) const {
    auto it = accounts_.find(account);
    if (it == accounts_.end()) throw std::invalid_argument("RiskEngine: account not registered");
    return it->second;
}

std::optional<Price> RiskEngine::market_protection_price(AccountId account, Side side,
                                                         std::optional<Price> reference) const {
    if (!reference) return std::nullopt;
    const Price band = state(account).limits.price_band_ticks;
    return side == Side::Buy ? checked::add(*reference, band) : checked::sub(*reference, band);
}

std::optional<RejectReason> RiskEngine::check(const Order& order, Timestamp now, const Snapshot& snapshot) {
    // Malformed input throws before any state changes.
    if (now < 0) {
        throw std::invalid_argument("RiskEngine::check: negative timestamp");
    }
    if (last_timestamp_ && now < *last_timestamp_) {
        throw std::invalid_argument("RiskEngine::check: timestamp went backwards");
    }
    if (order.quantity == 0) {
        throw std::invalid_argument("RiskEngine::check: quantity must be positive");
    }
    last_timestamp_ = now;

    // 1. Account.
    auto it = accounts_.find(order.account);
    if (it == accounts_.end()) return RejectReason::UnknownAccount;
    AccountState& account = it->second;
    const RiskLimits& limits = account.limits;

    // 2. Kill switch. Checked before the rate limit, so a killed account's
    // messages don't use up its rate budget.
    if (global_kill_switch_ || account.killed) return RejectReason::KillSwitch;

    // 3. Rate: at most N counted messages in (now - W, now].
    while (!account.recent.empty() && now - account.recent.front() >= limits.rate_window) {
        account.recent.pop_front();
    }
    if (account.recent.size() >= limits.max_orders_per_window) return RejectReason::RateLimited;
    account.recent.push_back(now);

    // 4. Order size.
    if (order.quantity > limits.max_order_quantity) return RejectReason::OrderQuantity;
    const std::int64_t quantity = checked::to_signed(order.quantity); // fits: bounded at registration

    // 5. Reference price.
    if (!snapshot.reference) return RejectReason::NoReferencePrice;
    const Price reference = *snapshot.reference;

    // 6. Price band. A market order is priced at the band edge, so it
    // passes by construction; anything that overflows is outside any band.
    Price limit_price = 0;
    try {
        if (order.type == OrderType::Market) {
            limit_price = *market_protection_price(order.account, order.side, reference);
        } else {
            limit_price = order.price;
            if (checked_abs(checked::sub(limit_price, reference)) > limits.price_band_ticks) {
                return RejectReason::PriceBand;
            }
        }
    } catch (const std::overflow_error&) {
        return RejectReason::PriceBand;
    }

    // 7. Notional at the worst price the order could actually execute at.
    // A buy fills at asks between the best ask and its limit, a sell at
    // bids between its limit and the best bid, and either fills at its own
    // limit if it rests. The largest |price| in that range is at one of
    // its ends; with negative prices that can be the best quote rather
    // than the limit.
    try {
        std::int64_t worst = checked_abs(limit_price);
        if (order.side == Side::Buy && snapshot.best_ask && *snapshot.best_ask <= limit_price) {
            worst = std::max(worst, checked_abs(*snapshot.best_ask));
        }
        if (order.side == Side::Sell && snapshot.best_bid && *snapshot.best_bid >= limit_price) {
            worst = std::max(worst, checked_abs(*snapshot.best_bid));
        }
        // worst × quantity > max  ⇔  worst > max / quantity, for positive
        // integers — and the division can't overflow.
        if (worst > limits.max_order_notional / quantity) return RejectReason::OrderNotional;
    } catch (const std::overflow_error&) {
        return RejectReason::OrderNotional;
    }

    // 8. Worst-case position: as if every open order on the same side,
    // and this one, filled in full. Overflow means "far beyond any limit".
    try {
        if (order.side == Side::Buy) {
            const std::int64_t worst_long =
                checked::add(checked::add(snapshot.position, checked::to_signed(snapshot.open_buy)), quantity);
            if (worst_long > limits.max_long) return RejectReason::PositionLimit;
        } else {
            const std::int64_t worst_short =
                checked::sub(checked::sub(snapshot.position, checked::to_signed(snapshot.open_sell)), quantity);
            if (worst_short < checked::neg(limits.max_short)) return RejectReason::PositionLimit;
        }
    } catch (const std::overflow_error&) {
        return RejectReason::PositionLimit;
    }

    return std::nullopt;
}

void RiskEngine::engage_kill_switch(AccountId account) {
    state(account).killed = true;
}

void RiskEngine::disengage_kill_switch(AccountId account) {
    state(account).killed = false;
}

bool RiskEngine::kill_switch_engaged(AccountId account) const {
    return global_kill_switch_ || state(account).killed;
}

} // namespace fulcrum

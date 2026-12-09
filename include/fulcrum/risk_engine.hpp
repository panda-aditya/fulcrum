#pragma once

#include "fulcrum/types.hpp"

#include <cstdint>
#include <deque>
#include <map>
#include <optional>

namespace fulcrum {

// Why a pre-trade check refused an order. The checks run in exactly this
// order and the first failure is the one reported, so the same input
// always gives the same reason.
enum class RejectReason {
    PriceOutOfRange,  // |price| above the venue's max_abs_price (checked by Venue, before any risk check)
    UnknownAccount,   // account was never registered (fail closed)
    KillSwitch,       // account's or global kill switch is engaged
    RateLimited,      // too many orders in the account's rate window
    OrderQuantity,    // quantity above max_order_quantity
    NoReferencePrice, // nothing to measure the price band (or protect a market order) against
    PriceBand,        // limit price too far from the reference price
    OrderNotional,    // worst-case notional above max_order_notional
    PositionLimit,    // worst-case position would breach max_long / max_short
};

const char* to_string(RejectReason reason);

// Per-account limits. All must be positive; register_account checks.
struct RiskLimits {
    Quantity max_order_quantity = 0;
    std::int64_t max_order_notional = 0;   // in tick·quantity units
    std::int64_t max_long = 0;             // largest position allowed, counting open buys
    std::int64_t max_short = 0;            // largest short allowed (as a positive number), counting open sells
    Price price_band_ticks = 0;            // a limit price may be at most this far from the reference
    std::uint32_t max_orders_per_window = 0;
    Timestamp rate_window = 0;             // simulated nanoseconds
    std::int64_t max_loss = 0;             // used by the loss-based kill switch (in Venue)
};

// Pre-trade risk checks. Pure with respect to the market: everything it
// needs about the account's position, open orders and prices comes in a
// Snapshot, so it never reads the book and can sit in front of any venue
// or broker unchanged. Its only state is per-account limits, rate-limit
// history and kill switches.
//
// Time comes from the input (a simulated timestamp on each message),
// never the wall clock, so replaying the same input gives the same
// decisions.
class RiskEngine {
public:
    // What risk needs to know about an incoming new or replace order.
    struct Order {
        AccountId account;
        Side side;
        OrderType type;
        Price price;        // limit price; ignored for Market
        Quantity quantity;
    };

    // The account's and market's state at the moment of the check.
    struct Snapshot {
        std::int64_t position = 0;          // signed
        Quantity open_buy = 0;              // resting buy quantity (excluding an order being replaced)
        Quantity open_sell = 0;             // resting sell quantity (excluding an order being replaced)
        std::optional<Price> reference;     // last trade, else mid, else a seed: the caller decides
        std::optional<Price> best_bid;
        std::optional<Price> best_ask;
    };

    // Throws std::invalid_argument if `account` is already registered or
    // any limit isn't positive.
    void register_account(AccountId account, const RiskLimits& limits);
    bool is_registered(AccountId account) const;
    const RiskLimits& limits(AccountId account) const; // throws if not registered

    // Runs every check in RejectReason order and returns the first failure,
    // or nullopt if the order may go. Every message that reaches the rate
    // check counts towards the rate limit, including ones a later check
    // rejects; a message rejected *by* the rate limit doesn't count, so a
    // throttled account recovers once its window clears. Cancels never
    // come through here, so an account can always cancel.
    //
    // Throws std::invalid_argument for malformed input: a negative
    // timestamp, or one earlier than the last timestamp checked.
    std::optional<RejectReason> check(const Order& order, Timestamp now, const Snapshot& snapshot);

    // The price a market order is treated as a limit at: the edge of the
    // account's price band on the order's side (reference + band for buys,
    // reference − band for sells). Fills beyond it never happen, so the
    // notional check on it is a real bound. nullopt without a reference.
    std::optional<Price> market_protection_price(AccountId account, Side side,
                                                 std::optional<Price> reference) const;

    // Kill switches. Engaged switches make check() return KillSwitch for
    // every new or replace order from the affected accounts; they stay
    // engaged until disengaged by hand. Throw std::invalid_argument for an
    // unregistered account.
    void engage_kill_switch(AccountId account);
    void disengage_kill_switch(AccountId account);
    void engage_global_kill_switch() { global_kill_switch_ = true; }
    void disengage_global_kill_switch() { global_kill_switch_ = false; }
    bool kill_switch_engaged(AccountId account) const; // account's own or the global switch
    bool global_kill_switch_engaged() const { return global_kill_switch_; }

private:
    struct AccountState {
        RiskLimits limits;
        bool killed = false;
        std::deque<Timestamp> recent; // timestamps of counted messages inside the window, oldest first
    };

    std::map<AccountId, AccountState> accounts_;
    bool global_kill_switch_ = false;
    std::optional<Timestamp> last_timestamp_;

    AccountState& state(AccountId account);
    const AccountState& state(AccountId account) const;
};

} // namespace fulcrum

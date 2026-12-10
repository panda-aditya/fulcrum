#pragma once

#include "fulcrum/matching_engine.hpp"
#include "fulcrum/position_keeper.hpp"
#include "fulcrum/risk_engine.hpp"

#include <optional>
#include <string>
#include <vector>

namespace fulcrum {

struct VenueConfig {
    SelfTradePolicy self_trade_policy = SelfTradePolicy::CancelResting;
    // The reference price before any trade or two-sided quote exists.
    // Mandatory, so there is always something to measure the price band
    // against: the constructor throws if it isn't set. Must be within
    // ±max_abs_price.
    std::optional<Price> reference_seed;
    // Every order price must satisfy |price| <= max_abs_price. Together
    // with the per-account position limits, this bounds every product the
    // position keeper forms. At most int64 max / 4.
    Price max_abs_price = 0;
};

// One instrument's trading venue: pre-trade risk, matching and position
// keeping behind a single deterministic API.
//
// Every inbound message carries a simulated timestamp, which must never
// go backwards. For each new or replace order the venue:
//   1. checks the price is within ±max_abs_price,
//   2. builds a risk snapshot (position from PositionKeeper, open
//      quantity from the book, reference price, best quotes) and runs
//      RiskEngine::check,
//   3. on a pass, sends it to the MatchingEngine and applies the trades
//      to positions.
//
// Market orders are never sent raw: they become limits at the band edge
// (RiskEngine::market_protection_price, clamped to ±max_abs_price), so
// they can't fill against stale quotes beyond what risk approved. Risk
// checks them at that same price. They never rest: GTC and IOC both
// become IOC, and FOK stays FOK, meaning "all of it within the band, or
// nothing".
//
// Kill switches: an engaged switch rejects new and replace orders with
// RejectReason::KillSwitch and cancels the account's resting orders, in
// arrival order. Cancels still work. Switches are engaged by hand
// (per account or global) or automatically when an account's total P&L
// at the last trade price reaches −max_loss. The loss check is
// message-granular: it runs after each message that traded, over every
// account that has ever had a fill, in ascending account id — so a trade
// between two accounts can trip a third account's limit through the mark.
// Fills inside a single message all complete first; that exposure was
// already approved by the worst-case position check when those orders
// were entered. Switches stay engaged until disengaged by hand.
//
// Fail-stop: per-account limits are checked at registration so that no
// single trade can overflow the books. If cumulative realized P&L over a
// very long run still overflows int64, the venue halts: that message
// reports the trades that executed, and every later message is answered
// with Status::Halted. It never carries on with a ledger missing fills.
class Venue {
public:
    enum class Status {
        Accepted,     // passed risk; see trades / resting quantity for what happened
        Rejected,     // refused before reaching the book; see reject_reason
        FokUnfilled,  // passed risk, but a fill-or-kill couldn't complete; nothing happened
        NotOwner,     // cancel or replace of another account's order; nothing happened
        UnknownOrder, // cancel or replace of an order that isn't resting (filled, cancelled, never existed)
        Halted,       // the venue is halted (see above); nothing happened, unless trades are listed
    };

    struct NewOrder {
        OrderId id;
        AccountId account;
        Side side;
        OrderType type;
        Price price;            // ignored for Market
        Quantity quantity;
        TimeInForce time_in_force = TimeInForce::GTC; // Market: GTC behaves as IOC; FOK is kept
    };

    struct Result {
        Status status = Status::Accepted;
        std::optional<RejectReason> reject_reason;
        std::vector<Trade> trades;
        Quantity resting_quantity = 0;
        std::vector<MatchingEngine::SelfTradeCancel> self_trade_cancelled;
        Quantity aggressor_cancelled_quantity = 0;
        // Accounts whose loss limit this message tripped, ascending, and the
        // resting orders cancelled because of it, in the order cancelled.
        std::vector<AccountId> killed_accounts;
        std::vector<OrderId> kill_cancelled;
    };

    // Throws std::invalid_argument for an invalid config.
    Venue(std::string symbol, VenueConfig config);

    // Throws std::invalid_argument if the account is already registered,
    // a limit isn't positive, or the limits are too large for this
    // venue's max_abs_price to keep the position keeper's arithmetic in
    // range.
    void register_account(AccountId account, const RiskLimits& limits);

    // Throws std::invalid_argument for malformed input: zero quantity, an
    // id that is already resting, or a timestamp that goes backwards.
    Result submit(const NewOrder& order, Timestamp now);

    // Cancels never go through risk or the rate limit, so an account can
    // always pull its orders.
    Result cancel(OrderId id, AccountId account, Timestamp now);

    // Partial cancel: cuts the order to `new_quantity` and keeps its place
    // in the queue. Like cancel, it skips risk and the rate limit, since it
    // only lowers exposure. Throws std::invalid_argument if `new_quantity`
    // is zero, or not below the order's remaining quantity (use cancel to
    // remove it); NotOwner and UnknownOrder are reported as for cancel.
    Result reduce(OrderId id, AccountId account, Quantity new_quantity, Timestamp now);

    // Re-checks risk as a new order on the same side, with the old order's
    // remaining quantity taken out of the account's open exposure. If
    // risk refuses, the original order stays exactly as it was.
    Result replace(OrderId id, AccountId account, Price new_price, Quantity new_quantity, Timestamp now);

    // Kill switches. Engaging cancels the affected resting orders and
    // returns their ids in the order cancelled. Disengaging lets new
    // orders through again; cancelled orders stay cancelled. Throw
    // std::invalid_argument for an unregistered account.
    std::vector<OrderId> engage_kill_switch(AccountId account);
    void disengage_kill_switch(AccountId account);
    std::vector<OrderId> engage_global_kill_switch();
    void disengage_global_kill_switch();
    bool kill_switch_engaged(AccountId account) const { return risk_.kill_switch_engaged(account); }

    // Last trade price, else the integer mid of a two-sided book
    // (bid + (ask − bid) / 2), else the configured seed.
    Price reference_price() const;
    std::optional<Price> last_trade_price() const { return last_trade_price_; }

    bool is_halted() const { return halted_; }
    const OrderBook& book() const { return engine_.book(); }
    const PositionKeeper& positions() const { return positions_; }
    const RiskEngine& risk() const { return risk_; }
    const VenueConfig& config() const { return config_; }

private:
    VenueConfig config_;
    MatchingEngine engine_;
    RiskEngine risk_;
    PositionKeeper positions_;
    std::optional<Price> last_trade_price_;
    std::optional<Timestamp> last_timestamp_;
    bool halted_ = false;

    void advance_clock(Timestamp now);
    bool price_in_range(Price price) const;
    RiskEngine::Snapshot snapshot_for(AccountId account, std::optional<OrderId> replacing) const;
    void record(Result& result, MatchingEngine::NewOrderResult&& engine_result);
    void check_loss_limits(Result& result);
    std::vector<OrderId> cancel_all_of(AccountId account);
};

const char* to_string(Venue::Status status);

} // namespace fulcrum

#pragma once

#include "fulcrum/broker/broker_gateway.hpp"
#include "fulcrum/position_keeper.hpp"
#include "fulcrum/risk_engine.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace fulcrum::broker {

class Journal;

struct AdapterConfig {
    AccountId account = 1;   // the account in RiskEngine and PositionKeeper
    std::string symbol;      // the one symbol this adapter trades
    // |price| bound for orders and fills, in ticks of $0.0001. With the
    // position limits it bounds every product the position keeper forms,
    // as in Venue. In (0, int64 max / 4].
    Price max_abs_price = 0;
    RiskLimits limits;
    // client_order_id = prefix + order id. Alpaca refuses a reused
    // client_order_id, so a new session should use a new prefix.
    std::string client_id_prefix = "fulcrum-";
    // A submit that got no answer counts as never received only when a
    // lookup by client_order_id finds nothing at least this long (in input
    // time) after it was sent: right after a timeout the broker may not
    // show an order it is still accepting. Positive.
    Timestamp unknown_grace = 30'000'000'000; // 30 s in ns
};

// Why an order was refused before it reached risk.
enum class Refusal {
    NotStarted,     // start() or reconcile() has not verified the broker's state
    Halted,         // a fill could not be represented; only cancels work
    Unreconciled,   // an earlier submit got no answer and the broker can't be asked yet
    DuplicateId,    // the order id was used before
    ZeroQuantity,
    MarketOrder,    // never sent: a market order could fill outside what risk approved
    FillOrKill,     // not supported by the gateway
    IllegalPrice,   // not a legal Alpaca equity limit price
    UnknownOrder,   // replace/cancel of an order that is not live
};
const char* to_string(Refusal refusal);

// Pre-trade risk and position keeping in front of a broker.
//
// Every order is checked by the same RiskEngine as Venue, with the
// account's position from the PositionKeeper and its open quantity from
// the adapter's own record of orders. Positions and P&L change only from
// the broker's fill reports, applied in the broker's order, each once.
//
// Exposure is never released early. An order counts against risk from the
// moment it is sent until the broker says it can no longer fill and every
// fill it reported has been booked:
//   - a submit with no answer stays reserved (state Unknown) until a
//     lookup by client_order_id finds it, or the operator releases it
//     with release_unknown(). Nothing is ever sent to settle it. No new
//     order passes risk, and no queued replacement is sent, while one is
//     unsettled or the fill feed could not be read;
//   - a terminal status (filled, canceled, expired) releases only what the
//     broker says did not fill; fills it reports but that have not arrived
//     yet stay reserved;
//   - a replace is a cancel followed by a new order, sent only once the
//     broker confirms the original was canceled (if it filled or expired
//     instead, the replacement is dropped); both are reserved until then.
//     A replace sets the new total for the whole chain of orders it
//     replaces: what they all filled is taken off.
//
// The adapter starts not started: start() enables orders only once the
// broker shows the symbol flat with no open orders. A fill for the symbol
// that matches none of the adapter's orders is booked (it is real
// exposure) and engages the kill switch, which then stays engaged until the
// fill is acknowledged. A fill that cannot be represented (price outside
// ±max_abs_price, a fractional quantity, int64 overflow in the position
// keeper) halts the adapter: it is kept, unbooked, for reconciliation, and
// only cancels go out afterwards. A journal write that fails also halts
// it.
//
// Every input carries a timestamp that must not go backwards. Given the
// same inputs and the same gateway answers, the adapter makes the same
// decisions and the same gateway calls, which is what the journal relies
// on.
class BrokerAdapter {
public:
    enum class OrderState {
        AwaitingOriginal, // a replacement held until its original is done; not sent
        Unknown,          // sent without an answer: may be live at the broker
        Working,          // live at the broker
        Done,             // the broker can't fill more and every fill is booked
        Rejected,         // refused by the broker, or never reached it
        NotSent,          // a replacement dropped before sending
    };

    struct TrackedOrder {
        OrderId id = 0;
        std::string client_order_id;
        std::string broker_order_id; // empty until the broker has answered
        Side side = Side::Buy;
        Price limit_price = 0;
        Quantity quantity = 0;
        TimeInForce time_in_force = TimeInForce::GTC;
        OrderState state = OrderState::Unknown;
        Timestamp sent_at = 0;      // input time of the submit
        Quantity prior_filled = 0;  // for a replacement: what the orders it replaced filled
        Quantity booked = 0;        // fills applied to the position keeper
        Quantity broker_filled = 0; // the broker's cumulative filled quantity
        bool broker_terminal = false;
        std::optional<BrokerOrderStatus> broker_status; // last status read; final once terminal
        bool cancel_wanted = false; // asked for by cancel(), replace() or the kill switch
        bool cancel_sent = false;   // the broker answered the cancel request
        std::optional<OrderId> replacement; // order held until this one is done
        std::optional<OrderId> replaces;    // for a replacement: its original

        bool operator==(const TrackedOrder&) const = default;
    };

    struct SubmitOutcome {
        enum class Status {
            Sent,           // the broker accepted it
            Queued,         // a replace: waiting for the original's cancel
            Refused,        // see refusal
            RiskRejected,   // see risk_reason
            BrokerRejected, // see broker_message
            Ambiguous,      // no answer: reserved until reconciled
        };
        Status status = Status::Refused;
        std::optional<Refusal> refusal;
        std::optional<RejectReason> risk_reason;
        std::string broker_message;

        bool operator==(const SubmitOutcome&) const = default;
    };

    struct Quote {
        Price bid = 0;
        Price ask = 0;
        bool operator==(const Quote&) const = default;
    };

    // Everything that decides what the adapter does next, for comparing
    // an adapter with one rebuilt from its journal. (RiskEngine's rate
    // window is private; compare the next decision for that.)
    struct State {
        bool started = false;
        bool halted = false;
        bool kill_switch = false;
        std::string fill_cursor;
        std::vector<TrackedOrder> orders; // ascending id
        std::int64_t position = 0;
        std::int64_t cost_basis = 0;
        std::int64_t realized = 0;
        Quantity open_buy = 0;
        Quantity open_sell = 0;
        std::optional<Price> last_fill_price;
        std::optional<Quote> quote;
        std::vector<Fill> unexplained_fills;
        std::vector<Fill> unbooked_fills;
        std::size_t unexplained_acknowledged = 0;
        std::optional<Timestamp> last_timestamp;
        std::uint64_t fills_applied = 0;
        bool fills_behind = false;
        bool ever_started = false;
        std::size_t mismatched_reports = 0;
        std::size_t released_unknowns = 0;

        bool operator==(const State&) const = default;
    };

    // Throws std::invalid_argument for a bad config: max_abs_price out of
    // range, a non-positive limit, or position limits too large for
    // max_abs_price (the same bound as Venue::register_account).
    // With a journal, every input and every gateway call and answer is
    // appended to it (see journal.hpp).
    BrokerAdapter(AdapterConfig config, BrokerGateway& gateway, Journal* journal = nullptr);

    // Fresh start: asks the broker for the symbol's position and open
    // orders. Orders are enabled only if it is flat with none open; the
    // fill feed is read from the broker's newest fill onwards. Returns
    // whether orders are now enabled. Refused once the adapter has ever
    // started (a restored one included): use reconcile().
    bool start(Timestamp now);

    // After rebuilding from a journal: settles unanswered submits, reads
    // every fill and every working order's status, then enables orders only
    // if all of that succeeded, the fill feed has caught up with the
    // broker's newest fill, and the broker's position and open orders (by
    // client_order_id, broker id, side, quantity and filled quantity)
    // match the adapter's. Nothing is sent, cancels included, until then.
    // Can be retried.
    bool reconcile(Timestamp now);

    // Disables orders until reconcile() succeeds. restore() calls it after
    // rebuilding an adapter from a journal: what the journal says may be
    // out of date, so nothing is sent until the broker has confirmed it.
    void require_reconcile();

    // Limit orders only. `type` Market and `time_in_force` FOK are refused.
    SubmitOutcome submit(OrderId id, Side side, OrderType type, Price limit_price, Quantity quantity,
                         TimeInForce time_in_force, Timestamp now);

    // Cancel-then-new. The replacement (new id, same side) is risk-checked
    // now with the original still reserved, and sent once the broker
    // confirms the original is done. Its size is the new total: what the
    // original filled is taken off it, and if nothing is left it is not
    // sent.
    SubmitOutcome replace(OrderId id, OrderId new_id, Price new_price, Quantity new_quantity, Timestamp now);

    // Asks the broker to cancel (retried by poll until it answers). False
    // if the order is not live.
    bool cancel(OrderId id, Timestamp now);

    // The latest market quote, used as the reference price before any fill
    // and as best bid/ask for risk. Throws std::invalid_argument unless
    // 0 < bid < ask <= max_abs_price.
    void update_quote(Price bid, Price ask, Timestamp now);

    // Settles unanswered submits, books new fills in the broker's order,
    // refreshes the status of working orders, retries cancels, sends
    // replacements whose original is done, and checks the loss limit.
    void poll(Timestamp now);

    // Engaging blocks new orders and cancels every live order.
    void engage_kill_switch(Timestamp now);
    // Refused (false) while an unexplained fill has not been acknowledged.
    bool disengage_kill_switch(Timestamp now);
    // The operator's release of an Unknown order the broker has no record
    // of. Refused (false) unless unknown_grace has passed since it was sent
    // and a lookup made now gets a definite "not found"; a lookup that
    // finds it settles it as usual instead. Only lookups go out, so it is
    // allowed before reconcile() too. After a release no new order passes
    // until the fill feed has been read; if the order turns up there its
    // fills are unexplained and engage the kill switch.
    bool release_unknown(OrderId id, Timestamp now);
    // Marks the first `count` unexplained fills as looked into. False if
    // there are fewer than that.
    bool acknowledge_unexplained_fills(std::size_t count, Timestamp now);

    State state() const;
    const TrackedOrder* find(OrderId id) const;
    bool started() const { return started_; }
    bool halted() const { return halted_; }
    const std::string& start_failure() const { return start_failure_; }
    const PositionKeeper& positions() const { return positions_; }
    const AdapterConfig& config() const { return config_; }

private:
    AdapterConfig config_;
    BrokerGateway& gateway_;
    Journal* journal_;
    RiskEngine risk_;
    PositionKeeper positions_;
    std::map<OrderId, TrackedOrder> orders_;
    std::map<std::string, OrderId> by_broker_id_;
    std::set<OrderId> used_ids_;
    std::set<std::string> booked_fill_ids_; // every fill booked or held, so none is applied twice
    std::string fill_cursor_;
    std::optional<Price> last_fill_price_;
    std::optional<Quote> quote_;
    std::vector<Fill> unexplained_fills_;
    std::size_t unexplained_acknowledged_ = 0;
    std::vector<Fill> unbooked_fills_;
    bool fills_behind_ = false; // a fill waits for an unsettled submit, or the last read failed
    bool ever_started_ = false; // start() can't be used again: reconcile()
    std::size_t mismatched_reports_ = 0; // order reports that didn't match the order
    std::size_t released_unknowns_ = 0;  // Unknown orders the operator released
    bool lookup_only_ = false;           // inside release_unknown(): send nothing
    std::optional<Timestamp> last_timestamp_;
    std::uint64_t fills_applied_ = 0;
    bool started_ = false;
    bool halted_ = false;
    std::string start_failure_;

    void record(nlohmann::json entry);

    // Gateway calls, journalled when a journal is attached.
    SubmitResponse call_submit(const OrderIntent& intent);
    CancelResponse call_cancel(const std::string& broker_order_id);
    LookupResponse call_lookup(const std::string& client_order_id);
    FillPage call_fills(const std::string& after);
    Baseline call_baseline();

    void advance_clock(Timestamp now);
    std::optional<Refusal> local_refusal(OrderId id, OrderType type, Price price, Quantity quantity,
                                         TimeInForce tif) const;
    RiskEngine::Snapshot snapshot() const;
    std::optional<Price> reference_price() const;
    Quantity reserved(const TrackedOrder& order) const;
    bool live(const TrackedOrder& order) const;
    bool any_unknown() const;

    void send(TrackedOrder& order, SubmitOutcome* outcome);
    void settle_unknown();
    bool read_fills();       // true if it read to the end of the feed
    void book(const Fill& fill);
    bool refresh_statuses(); // true if every working order's status was read
    void send_cancels();
    void finish_orders();
    void check_loss_limit();
    void engage_kill_switch_internal();
    bool apply_report(TrackedOrder& order, const OrderReport& report); // false if it isn't this order
    bool sync(); // true if every read succeeded and nothing is unsettled
};

const char* to_string(BrokerAdapter::OrderState state);
const char* to_string(BrokerAdapter::SubmitOutcome::Status status);

} // namespace fulcrum::broker

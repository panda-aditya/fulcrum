#pragma once

#include "fulcrum/types.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

// The boundary between BrokerAdapter and a broker. Everything crossing it
// is plain data, so the adapter can be driven by a real broker, a scripted
// fake, or a journal being replayed, and behave identically.
namespace fulcrum::broker {

// An order's state as the broker reports it.
enum class BrokerOrderStatus {
    New,             // accepted, working, nothing filled
    PartiallyFilled, // working, some filled
    PendingCancel,   // cancel requested, may still fill
    Filled,          // terminal
    Canceled,        // terminal; may have filled partly first
    Expired,         // terminal; may have filled partly first
    Rejected,        // terminal; nothing filled
    Other,           // anything else the broker says; treated as working
};

// True once the broker will never fill any more of the order.
bool is_terminal(BrokerOrderStatus status);
const char* to_string(BrokerOrderStatus status);

// An order as sent to the broker. Limit orders only: the adapter refuses
// market orders and fill-or-kill before anything is built.
struct OrderIntent {
    std::string client_order_id;
    std::string symbol;
    Side side = Side::Buy;
    Price limit_price = 0; // ticks of $0.0001
    Quantity quantity = 0;
    TimeInForce time_in_force = TimeInForce::GTC; // GTC is sent as a DAY order; IOC as IOC

    bool operator==(const OrderIntent&) const = default;
};

struct OrderReport {
    std::string broker_order_id;
    std::string client_order_id;
    std::string symbol;
    Side side = Side::Buy;
    Quantity quantity = 0;
    Quantity filled_quantity = 0; // the broker's cumulative filled quantity
    BrokerOrderStatus status = BrokerOrderStatus::New;

    bool operator==(const OrderReport&) const = default;
};

// One execution, as the broker reports it in its activity feed.
struct Fill {
    std::string activity_id; // unique, and in the broker's own order
    std::string broker_order_id;
    std::string symbol;
    Side side = Side::Buy;
    Price price = 0;
    Quantity quantity = 0;
    // Non-empty when the activity's id and symbol were read but the rest
    // could not be (a fractional or out-of-range quantity, a bad price): it
    // is still a real execution, so the adapter must see it.
    std::string problem;

    bool operator==(const Fill&) const = default;
};

// How a broker call ended.
//   Ok        — the broker answered and did what was asked.
//   Rejected  — the broker answered no (or, for a lookup, "not found").
//   Ambiguous — no usable answer: the request may or may not have taken
//               effect, so the caller must assume it might have.
enum class Outcome { Ok, Rejected, Ambiguous };
const char* to_string(Outcome outcome);

struct SubmitResponse {
    Outcome outcome = Outcome::Ambiguous;
    std::string broker_order_id; // set when Ok
    std::string message;         // the broker's reason when Rejected

    bool operator==(const SubmitResponse&) const = default;
};

struct CancelResponse {
    Outcome outcome = Outcome::Ambiguous; // Ok: cancel requested, not yet confirmed
    std::string message;

    bool operator==(const CancelResponse&) const = default;
};

struct LookupResponse {
    Outcome outcome = Outcome::Ambiguous; // Ok: found; Rejected: the broker has no such order
    std::optional<OrderReport> report;

    bool operator==(const LookupResponse&) const = default;
};

struct FillPage {
    Outcome outcome = Outcome::Ambiguous;
    std::vector<Fill> fills; // oldest first
    bool more = false;       // a full page: ask again after the last fill

    bool operator==(const FillPage&) const = default;
};

// The broker's view of one symbol before the adapter starts trading it.
struct Baseline {
    Outcome outcome = Outcome::Ambiguous;
    std::int64_t position = 0;  // signed shares
    std::vector<OrderReport> open_orders; // orders for the symbol that can still fill
    // The account's newest fill activity (empty if none), read both before
    // and after the position and open orders and the same both times, so
    // no fill lands between the snapshot and the cursor.
    std::string last_fill_id;

    bool operator==(const Baseline&) const = default;
};

// Implementations must not throw: anything that goes wrong is an answer,
// usually Ambiguous.
class BrokerGateway {
public:
    virtual ~BrokerGateway() = default;

    virtual SubmitResponse submit(const OrderIntent& intent) = 0;
    // Asks the broker to cancel. Ok means the request was accepted, not
    // that the order is done: only a later status says that.
    virtual CancelResponse cancel(const std::string& broker_order_id) = 0;
    virtual LookupResponse lookup(const std::string& client_order_id) = 0;
    // Fills after the activity `after_activity_id` (from the start when
    // empty), oldest first, one page. Every symbol on the account.
    virtual FillPage fills_after(const std::string& after_activity_id) = 0;
    virtual Baseline baseline(const std::string& symbol) = 0;
};

} // namespace fulcrum::broker

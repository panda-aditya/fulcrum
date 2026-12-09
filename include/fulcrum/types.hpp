#pragma once

#include <cstdint>

namespace fulcrum {

// Prices are represented as integer ticks, not floating point.
// Two prices that should be equal can differ in their last bit under
// floating point, which is a real source of bugs in trading systems.
// Convert to real currency only at the display layer, using your
// instrument's tick size (e.g. price_in_rupees = ticks * tick_size).
using Price = std::int64_t;

using Quantity = std::uint64_t;
using OrderId = std::uint64_t;

// The participant an order belongs to. Positions, risk limits and
// self-trade prevention are all keyed by account.
using AccountId = std::uint32_t;

// Assigned on insertion. Used for time priority instead of a wall-clock
// timestamp: no clock resolution/skew issues, and — more importantly —
// it makes the book's state a pure function of the *order* operations
// arrive in, not *when* they happened to run. That property is what
// makes deterministic replay possible.
using SequenceNumber = std::uint64_t;

// Simulated time in nanoseconds, carried on each inbound message by the
// caller (a replay or backtest clock). Used for rate limits only — never
// for priority — and never read from the wall clock, so replay stays
// deterministic.
using Timestamp = std::int64_t;

enum class Side {
    Buy,
    Sell,
};

enum class OrderType {
    Limit,
    Market,
};

// What happens to any quantity that isn't matched immediately.
//   GTC (Good-Til-Cancelled) — rests on the book. Only meaningful for
//     Limit orders; a Market order has no price to rest at, so it
//     behaves like IOC regardless of what's requested here.
//   IOC (Immediate-Or-Cancel) — fill what you can right now, drop the rest.
//   FOK (Fill-Or-Kill)        — fill the entire quantity right now, or
//     don't execute at all. Checked before any trade happens, so a
//     failed FOK leaves the book completely untouched.
enum class TimeInForce {
    GTC,
    IOC,
    FOK,
};

// What happens when an incoming order would trade against a resting order
// from the same account. Either way, no trade between the two is created.
//   CancelResting   — cancel the resting order and keep matching against
//     whatever is behind it. The default: the newest instruction wins.
//   CancelAggressor — stop matching and drop the incoming order's
//     remainder, even for GTC: resting it would cross the account's own
//     order and leave the book crossed. The resting order is untouched.
enum class SelfTradePolicy {
    CancelResting,
    CancelAggressor,
};

} // namespace fulcrum

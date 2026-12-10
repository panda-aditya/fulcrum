#pragma once

#include "latency_histogram.hpp"
#include "stopwatch.hpp"

#include "fulcrum/types.hpp"

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace fulcrum::bench {

enum class WorkloadKind {
    Book,        // add and cancel straight on OrderBook
    Engine,      // GTC limit orders and cancels through MatchingEngine
    EngineFok,   // as Engine, with 20% of orders fill-or-kill
    Venue,       // the full path through Venue, with generous limits
    VenueStrict, // as Venue, with limits that reject and kill (not a headline number)
};

const char* name(WorkloadKind kind);

// How each timed call is classified.
enum class OpKind {
    Add,      // an order that rested or left without trading (or a book add)
    Trade,    // an order that traded
    Cancel,   // a cancel that removed an order
    Rejected, // refused: risk reject, unfilled FOK, unknown or wrong-owner cancel
};
inline constexpr std::size_t kOpKinds = 4;
const char* name(OpKind kind);

// One input message, generated before any timing starts.
struct Message {
    enum class Type : std::uint8_t { Add, Cancel };
    Type type;
    Side side;
    TimeInForce time_in_force;
    AccountId account;
    OrderId id;
    Price price;
    Quantity quantity;
    Timestamp timestamp_ns;
};

// A continuous message sequence: the first `warmup` messages are replayed
// untimed into a fresh target, then the rest are measured.
struct Stream {
    WorkloadKind kind;
    std::vector<Message> messages;
    std::size_t warmup = 0;
};

Stream make_stream(WorkloadKind kind, std::uint64_t seed, std::size_t warmup, std::size_t events);

// What one pass did. Two passes over the same stream must agree on every
// field except the timings.
struct PassOutcome {
    std::uint64_t calls = 0;            // measured calls actually made
    std::uint64_t skipped = 0;          // engine cancels of orders already gone, never sent
    std::uint64_t trades = 0;
    std::size_t book_orders_start = 0;  // resting orders when the measured part began
    std::size_t book_orders_end = 0;
    std::map<std::string, std::uint64_t> outcomes; // e.g. venue statuses and reject reasons
    std::uint64_t result_hash = 0;      // every measured result, then the final state
    std::uint64_t state_hash = 0;       // the final book (and ledger, for a venue) only
    std::uint64_t checksum = 0;         // cheap per-call summary, also computed by the throughput pass

    bool same_work_as(const PassOutcome& other) const;
};

struct LatencyPass {
    PassOutcome outcome;
    std::array<LatencyHistogram, kOpKinds> by_op;
    LatencyHistogram all;
    std::uint64_t migrated = 0;         // samples discarded because the thread changed core
    std::vector<bool> sent;             // per measured message: was a call made
};

struct ThroughputPass {
    std::uint64_t calls = 0;
    std::uint64_t checksum = 0;
    std::uint64_t state_hash = 0;
    double elapsed_ns = 0;
};

// Times every measured call separately.
LatencyPass run_latency_pass(const Stream& stream, const Stopwatch& stopwatch);

// Times the whole measured part with one clock read at each end. `sent`
// comes from a latency pass, so no "is it still resting?" check runs
// inside the timer.
ThroughputPass run_throughput_pass(const Stream& stream, const std::vector<bool>& sent);

} // namespace fulcrum::bench

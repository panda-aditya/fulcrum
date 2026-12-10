#pragma once

#include "fulcrum/lobster.hpp"
#include "fulcrum/venue.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <istream>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>

// Replays a LOBSTER message file through a Venue and checks the book
// against LOBSTER's orderbook file after every message.
//
// Every LOBSTER limit order rests for account kPassive. A visible
// execution becomes an IOC limit from kAggressor on the other side, at
// the execution price for the executed size, so our matching engine
// chooses which resting order fills and can be checked against the one
// LOBSTER names. Partial cancels use Venue::reduce, which keeps queue
// position as Nasdaq does.
//
// Orders resting before the file starts are unknown, so the first
// orderbook row becomes anonymous liquidity: one order per level. Events
// for unknown ids at a price with anonymous liquidity take their size
// from it; an execution against it is "unverifiable", never "agreed",
// because its real order identity isn't known.
//
// Everything is integer and depends only on the input, so the same files
// give the same stats and hash on every platform.
namespace fulcrum::lobster {

struct ReplayConfig {
    // Highest |price| the venue accepts, in LOBSTER ticks ($0.0001); the
    // default is $100,000. The position limits are derived from it, so the
    // venue always accepts them.
    Price max_abs_price = 1'000'000'000;
};

struct ReplayStats {
    std::uint64_t messages = 0;
    std::array<std::uint64_t, 8> by_type{}; // indexed by EventType value, 1..7

    // Book agreement. The first row only initialises the book, so it is
    // not scored. A row agrees when our top N occupied levels equal its
    // occupied levels exactly, on both sides.
    std::uint64_t rows_scored = 0;
    std::uint64_t rows_agreed = 0;
    // Rows agreeing before the first problem of any kind (a row mismatch, a
    // wrong or contradicted fill, an inconsistency, a stale event, a
    // skipped crossing submit or a venue reject): the trusted prefix.
    std::uint64_t rows_agreed_before_divergence = 0;
    std::optional<std::size_t> first_divergent_line;  // first row that disagreed
    std::optional<std::size_t> first_wrong_fill_line; // first execution filled differently
    std::optional<std::size_t> first_problem_line;    // first problem of any kind

    // Every visible execution (type 4) lands in exactly one of these.
    std::uint64_t executions_agreed = 0;      // one fill, against the order LOBSTER names, at its price and size
    std::uint64_t executions_wrong = 0;       // our engine filled something else
    std::uint64_t executions_unverifiable = 0; // one exact fill against anonymous liquidity
    std::uint64_t executions_unobservable = 0; // unknown id priced beyond the first row's view: no history
    std::uint64_t executions_contradicted = 0; // unknown id where the first row says none could be, or a known
                                               // order on the other side or at another price
    std::uint64_t executions_stale = 0;       // names an order our replay already removed
    std::uint64_t executions_rejected = 0;    // the venue refused the IOC
    std::uint64_t executions_in_first_message = 0; // already in row 1, so nothing to decide

    // Cancels and deletes (types 2 and 3) that couldn't be applied.
    std::uint64_t outside_known_depth = 0; // unknown id priced beyond the first row's view: skipped
    std::uint64_t contradicted = 0;        // unknown id where the first row says none could be: skipped
    std::uint64_t stale = 0;               // names an order our replay already removed: skipped

    std::uint64_t inconsistent = 0;           // sizes, sides or prices that don't add up with our book
    std::uint64_t crossing_submits_skipped = 0; // a submit that would trade against our book: skipped
    std::uint64_t venue_rejects = 0;          // anything the venue didn't accept
    std::map<RejectReason, std::uint64_t> rejects_by_reason;

    Quantity hidden_volume = 0; // type 5
    Quantity cross_volume = 0;  // type 6
    std::uint64_t halts = 0;    // type 7
};

// True when nothing disagreed and nothing was skipped or refused. Fills
// against anonymous liquidity are allowed: they agree as far as the data
// can show.
bool fully_agreed(const ReplayStats& stats);

class ReplayError : public std::runtime_error {
public:
    ReplayError(std::size_t line, const std::string& what)
        : std::runtime_error("line " + std::to_string(line) + ": " + what), line_(line) {}
    std::size_t line() const { return line_; }

private:
    std::size_t line_;
};

class Replayer {
public:
    static constexpr AccountId kPassive = 1;
    static constexpr AccountId kAggressor = 2;

    explicit Replayer(ReplayConfig config = {});

    // The first message and its orderbook row (the book after it), with the
    // number of levels in the orderbook file. Builds the starting book;
    // call once, before apply.
    void initialise(const Message& first, const BookRow& row, std::size_t levels, std::size_t line);

    // Every later message with its row: applies the message, then scores
    // the row. Throws ReplayError if time goes backwards.
    void apply(const Message& message, const BookRow& row, std::size_t line);

    // Folds the final book into the hash and returns it. Call once, last.
    std::uint64_t finish();

    const ReplayStats& stats() const { return stats_; }
    const Venue& venue() const; // throws std::logic_error before initialise

private:
    enum class TargetKind { Known, Anonymous, Stale, Unobservable, Contradicted };
    struct Target {
        TargetKind kind;
        OrderId internal = 0;
    };

    ReplayConfig config_;
    std::optional<Venue> venue_;
    std::size_t levels_ = 0;
    ReplayStats stats_;
    std::uint64_t hash_ = 14695981039346656037ULL; // FNV-1a 64 offset basis
    Timestamp last_time_ = 0;
    bool finished_ = false;
    // The worst price each side of row 1 showed, if that side was full:
    // only orders priced beyond it can be missing from our book.
    std::optional<Price> initial_worst_bid_;
    std::optional<Price> initial_worst_ask_;

    // Every venue order id comes from here, whatever its source, so feed
    // ids can never collide with ours.
    OrderId next_internal_ = 1;
    std::unordered_map<OrderId, OrderId> feed_to_internal_;
    std::unordered_map<OrderId, OrderId> internal_to_feed_;
    // Anonymous liquidity: one order per side and price.
    std::map<std::pair<Side, Price>, OrderId> anonymous_;
    std::unordered_map<OrderId, std::pair<Side, Price>> anonymous_by_id_;
    // Feed ids of known orders the venue removed before the feed did (a
    // wrong fill, a kill switch, self-trade prevention), with the quantity
    // the feed still thinks rests when that is known. An entry is retired
    // when the feed deletes the order, executes or cancels the rest of it,
    // or reuses its id, so it lasts only while the feed still refers to
    // the order. Lookups only, never iterated, so the unordered container
    // can't affect any result.
    std::unordered_map<OrderId, std::optional<Quantity>> removed_early_;

    Venue& venue_ref();
    OrderId allocate(std::size_t line);
    Target resolve(const Message& message) const;
    bool beyond_initial_view(Side side, Price price) const;
    void count(const Message& message, std::size_t line);
    void problem(std::size_t line);
    void check_time(Timestamp time, std::size_t line);
    void record(const Venue::Result& result, std::size_t line);
    void release_gone(const Venue::Result& result, std::optional<OrderId> expected);
    void release(OrderId internal, bool early, std::optional<Quantity> feed_remaining = std::nullopt);
    void retire_stale(const Message& message);

    void submit(const Message& message, std::size_t line);
    void cancel_part(const Message& message, const Target& target, bool is_delete, std::size_t line);
    void execute(const Message& message, const Target& target, std::size_t line);
    void score(const BookRow& row, std::size_t line);

    void fold(std::uint64_t value);
    void fold_signed(std::int64_t value) { fold(static_cast<std::uint64_t>(value)); }
};

struct ReplayReport {
    ReplayStats stats;
    std::uint64_t hash = 0;
    std::size_t levels = 0;
};

// Reads both files to the end. Throws ParseError for a malformed line, and
// ReplayError if the files are empty, have different numbers of lines, or
// time goes backwards.
ReplayReport replay(std::istream& messages, std::istream& orderbook, ReplayConfig config = {});

} // namespace fulcrum::lobster

#pragma once

#include "fulcrum/lobster.hpp"
#include "fulcrum/venue.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <istream>
#include <deque>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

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
    // After a row disagrees, set every price in view to what the row shows
    // (counted), so that one disagreement doesn't carry through the rest of
    // the file. Off: the replay runs on its own book from row 1 on.
    bool repair = false;
    // The message file holds every message, not only those within the N
    // levels (LOBSTER's own files never do; the generated complete fixtures
    // do). Then nothing is set from the rows: any difference beyond the
    // visible levels shows up as a disagreeing row when its price comes
    // into view.
    bool complete = false;
};

struct ReplayStats {
    std::uint64_t messages = 0;
    std::array<std::uint64_t, 8> by_type{}; // indexed by EventType value, 1..7

    // Book agreement. The first row only initialises the book, so it is
    // not scored. A row agrees when our top N occupied levels equal its
    // occupied levels exactly, on both sides.
    std::uint64_t rows_scored = 0;
    std::uint64_t rows_agreed = 0;
    std::uint64_t rows_top_agreed = 0; // best bid and best ask agree, price and size
    std::uint64_t rows_agreed_after_resync = 0; // of rows_agreed, rows where this message's resync changed a price
    // Rows agreeing before the first problem of any kind (a row mismatch, a
    // wrong or contradicted fill, an inconsistency, a stale event, a
    // skipped crossing submit or a venue reject): the trusted prefix.
    std::uint64_t rows_agreed_before_divergence = 0;
    std::optional<std::size_t> first_divergent_line;  // first row that disagreed
    std::optional<std::size_t> first_wrong_fill_line; // first execution filled differently
    std::optional<std::size_t> first_problem_line;    // first problem of any kind

    // Every visible execution (type 4) lands in exactly one of these. The
    // fills of one sweep (visible executions at the same time against the
    // same side) are judged together: LOBSTER doesn't list them in queue
    // order, so a fill agrees when the sweep as a whole filled every order
    // it names by exactly the named sizes.
    std::uint64_t executions_agreed = 0;      // one fill, against the order LOBSTER names, at its price and size
    std::uint64_t executions_wrong = 0;       // our engine filled something else
    std::uint64_t executions_unverifiable = 0; // one exact fill against anonymous liquidity
    std::uint64_t executions_after_resync = 0; // names an order a resync trim changed: can't be checked
    std::uint64_t executions_unobservable = 0; // unknown id priced out of view before it: no history
    std::uint64_t executions_contradicted = 0; // unknown id where the previous row says none could be, or a
                                               // known order on the other side or at another price
    std::uint64_t executions_stale = 0;       // names an order our replay already removed
    std::uint64_t executions_rejected = 0;    // the venue refused the IOC
    std::uint64_t executions_in_first_message = 0; // already in row 1, so nothing to decide

    // Cancels and deletes (types 2 and 3) that couldn't be applied.
    std::uint64_t outside_known_depth = 0; // unknown id priced out of view before it: skipped
    std::uint64_t contradicted = 0;        // unknown id where the previous row says none could be: skipped
    std::uint64_t stale = 0;               // names an order our replay already removed: skipped

    std::uint64_t inconsistent = 0;           // sizes, sides or prices that don't add up with our book
    std::uint64_t crossing_submits_skipped = 0; // a submit that would trade against our book: skipped
    std::uint64_t submits_requeued = 0; // a submit placed ahead of known orders with higher reference numbers
    // After a sweep, at a price where a guess cut known orders: quantity we
    // held for orders beyond what their messages leave them, given back to
    // the cut orders, which really rest.
    Quantity feed_size_corrected = 0;
    std::uint64_t venue_rejects = 0;          // anything the venue didn't accept
    std::map<RejectReason, std::uint64_t> rejects_by_reason;

    // The moving window. LOBSTER's message file only holds messages priced
    // within the file's N levels at the time, so a price that comes into
    // view can hold orders placed, or have lost orders cancelled, while it
    // was out of view. Each such price is set to what the row shows: these
    // count what that took. Expected on real data, so not problems; zero
    // on a file that holds every message.
    std::uint64_t levels_resynced = 0; // prices whose depth had to change
    Quantity resync_added = 0;         // anonymous quantity added
    Quantity resync_trimmed = 0;       // quantity taken from the back of a queue
    std::uint64_t orders_trimmed = 0;  // known orders removed entirely by a trim
    Quantity resync_swapped = 0;       // a trimmed order turned out real: its events taken from the back instead
    Quantity resync_restored = 0;      // a delete showed an order lost size out of view: put back as unknown liquidity
    std::uint64_t resync_would_cross = 0; // a price entering view would cross our book: not added (a problem)

    // Repair mode only (ReplayConfig::repair).
    std::uint64_t rows_repaired = 0;   // rows that disagreed, after which every price in view was set from them
    std::uint64_t levels_repaired = 0; // prices that had to change
    Quantity repair_added = 0;
    Quantity repair_trimmed = 0;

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
    enum class TargetKind { Known, Anonymous, Swapped, Stale, Unobservable, Contradicted };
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
    // The view: the worst price each side of the previous row showed, if
    // that side was full. Prices beyond it were out of view, so messages for
    // them were left out of the file; without it, the whole side was in view.
    std::optional<Price> view_worst_bid_;
    std::optional<Price> view_worst_ask_;

    // Every venue order id comes from here, whatever its source, so feed
    // ids can never collide with ours.
    OrderId next_internal_ = 1;
    std::unordered_map<OrderId, OrderId> feed_to_internal_;
    std::unordered_map<OrderId, OrderId> internal_to_feed_;
    // Anonymous liquidity, per side and price in queue order. Created from
    // row 1 and whenever a price comes into view holding more than we know of.
    std::map<std::pair<Side, Price>, std::deque<OrderId>> anonymous_;
    std::unordered_map<OrderId, std::pair<Side, Price>> anonymous_by_id_;
    // Feed ids of known orders the venue removed before the feed did (a
    // wrong fill, a kill switch, self-trade prevention), with the quantity
    // the feed still thinks rests when that is known. An entry is retired
    // when the feed deletes the order, executes or cancels the rest of it,
    // or reuses its id, so it lasts only while the feed still refers to
    // the order. Lookups only, never iterated, so the unordered container
    // can't affect any result.
    std::unordered_map<OrderId, std::optional<Quantity>> removed_early_;
    // What resync trims took from known orders, by feed id, whether or not
    // the order still rests. Used when the feed later uses that order: the
    // trim guessed wrong. Lookups only.
    struct Trimmed {
        Side side = Side::Buy;
        Price price = 0;
        Quantity quantity = 0;
    };
    std::unordered_map<OrderId, Trimmed> trimmed_;
    // Feed ids of known orders that rested while their price was out of
    // view, so the file can have left out cancels of part of them. Lookups
    // only.
    std::unordered_set<OrderId> exposed_;
    // Our ids of anonymous orders that rested while their price was out of
    // view: the file may have cancelled them unseen. Lookups only.
    std::unordered_set<OrderId> exposed_anonymous_;
    // What the feed's own messages say each known order still holds: its
    // submitted size less every partial cancel and visible execution naming
    // it. Lookups only.
    std::unordered_map<OrderId, Quantity> feed_size_;
    bool resynced_ = false; // this message's resync changed a price

    // The open sweep.
    struct SweepFill {
        OrderId named = 0; // our id for the order the message names
        TargetKind kind = TargetKind::Known;
        std::size_t line = 0;
        // A trim or a take from the back had cut the named order, or the
        // fill took an order that rested out of view: it can't be judged.
        bool guessed = false;
    };
    struct SweepTally {
        std::uint64_t agreed = 0, unverifiable = 0, after_resync = 0, wrong = 0;
        std::optional<std::size_t> first_wrong;
    };
    struct Sweep {
        Timestamp time = 0;
        Side side = Side::Buy;
        std::vector<SweepFill> fills;
        std::map<OrderId, Quantity> named;  // what the messages say each order filled
        std::map<OrderId, Quantity> filled; // what our engine filled from each order
        std::set<OrderId> off_price;        // filled at another price than its message's
        // Orders filled in place of the one a message named, for a later
        // message of the sweep that names them.
        std::map<OrderId, OrderId> taken; // feed id -> our id
        std::map<std::pair<Side, Price>, std::vector<OrderId>> taken_anonymous;
        SweepTally counted;                   // what stats_ holds for this sweep
        std::vector<std::size_t> prefix_rows; // rows counted as before any problem
    };
    std::optional<Sweep> sweep_;

    Venue& venue_ref();
    OrderId allocate(std::size_t line);
    Target resolve(const Message& message) const;
    bool out_of_view(Side side, Price price) const;
    void set_view(const BookRow& row);
    void move_view(const BookRow& row);
    bool been_out_of_view(Side side, Price price) const;
    void mark_exposed(Side side, std::optional<Price> before, std::optional<Price> after);
    struct DepthChange {
        Side side;
        Price price;
        Quantity have; // ours
        Quantity want; // the row's
    };
    void resync(const BookRow& row, Timestamp time, std::size_t line, bool whole_view);
    void collect_changes(Side side, const std::vector<Level>& now, bool whole_view,
                         std::vector<DepthChange>& out) const;
    void add_anonymous(Side side, Price price, Quantity quantity, Timestamp time, std::size_t line,
                       Quantity& added);
    std::optional<OrderId> rest_anonymous(Side side, Price price, Quantity quantity, Timestamp time, std::size_t line);
    void trim(Side side, Price price, Quantity excess, Timestamp time, std::size_t line, Quantity& trimmed);
    Quantity take_from_back(Side side, Price price, Quantity quantity, Timestamp time, std::size_t line);
    void consume_trimmed(OrderId feed_id, Quantity quantity, bool forget);
    void swap(const Message& message, std::size_t line);
    void tally_sweep();
    void close_sweep();
    void realign(Side side, Price price, Timestamp time, std::size_t line);
    void count(const Message& message, std::size_t line);
    void problem(std::size_t line);
    void check_time(Timestamp time, std::size_t line);
    void record(const Venue::Result& result, std::size_t line);
    void release_gone(const Venue::Result& result, std::optional<OrderId> expected, const Sweep* sweep = nullptr);
    void release(OrderId internal, bool early, std::optional<Quantity> feed_remaining = std::nullopt);
    void retire_stale(const Message& message);

    void submit(const Message& message, std::size_t line);
    void rest_known(OrderId feed, Side side, Price price, Quantity quantity, Timestamp time, std::size_t line);
    void cancel_part(const Message& message, const Target& target, bool is_delete, std::size_t line);
    void execute(const Message& message, const Target& target, std::size_t line);
    bool score(const BookRow& row, std::size_t line); // true when the row agrees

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

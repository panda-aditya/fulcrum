#include "fulcrum/lobster_replay.hpp"

#include "fulcrum/checked_math.hpp"

#include <algorithm>
#include <deque>
#include <limits>
#include <numeric>
#include <vector>

namespace fulcrum::lobster {

namespace {

constexpr std::uint64_t kFnvPrime = 1099511628211ULL;

Side opposite(Side side) { return side == Side::Buy ? Side::Sell : Side::Buy; }

bool crosses(Side side, Price price, const OrderBook& book) {
    if (side == Side::Buy) {
        const auto ask = book.best_ask();
        return ask && price >= *ask;
    }
    const auto bid = book.best_bid();
    return bid && price <= *bid;
}

bool same_levels(const std::vector<std::pair<Price, Quantity>>& ours, const std::vector<Level>& theirs) {
    if (ours.size() != theirs.size()) return false;
    for (std::size_t i = 0; i < ours.size(); ++i) {
        if (ours[i].first != theirs[i].price || ours[i].second != theirs[i].size) return false;
    }
    return true;
}

// The best level on one side: both empty, or the same price and size.
bool same_top(const std::vector<std::pair<Price, Quantity>>& ours, const std::vector<Level>& theirs) {
    if (ours.empty() || theirs.empty()) return ours.empty() && theirs.empty();
    return ours.front().first == theirs.front().price && ours.front().second == theirs.front().size;
}

// Limits that never bind on real data, but stay inside what Venue accepts
// for this max_abs_price.
RiskLimits replay_limits(Price max_abs_price) {
    const std::int64_t position_limit =
        std::min<std::int64_t>(std::int64_t{1} << 31, (checked::kMax / 4) / max_abs_price);
    RiskLimits limits;
    limits.max_order_quantity = static_cast<Quantity>(position_limit);
    limits.max_order_notional = checked::kMax / 4;
    limits.max_long = position_limit;
    limits.max_short = position_limit;
    limits.price_band_ticks = 2 * max_abs_price;
    limits.max_orders_per_window = std::numeric_limits<std::uint32_t>::max();
    limits.rate_window = 1;
    limits.max_loss = checked::kMax / 4;
    return limits;
}

void add_volume(Quantity& total, Quantity size, std::size_t line) {
    if (size > std::numeric_limits<Quantity>::max() - total) throw ReplayError(line, "volume total overflows");
    total += size;
}

} // namespace

bool fully_agreed(const ReplayStats& s) {
    return s.rows_agreed == s.rows_scored && s.executions_in_first_message == 0 && s.executions_wrong == 0 &&
           s.executions_unobservable == 0 &&
           s.executions_contradicted == 0 && s.executions_stale == 0 && s.executions_rejected == 0 &&
           s.outside_known_depth == 0 && s.contradicted == 0 && s.stale == 0 && s.inconsistent == 0 &&
           s.crossing_submits_skipped == 0 && s.venue_rejects == 0 && s.resync_would_cross == 0;
}

Replayer::Replayer(ReplayConfig config) : config_(config) {
    if (config_.max_abs_price <= 0 || config_.max_abs_price > checked::kMax / 4) {
        throw std::invalid_argument("ReplayConfig: max_abs_price must be in (0, int64 max / 4]");
    }
}

const Venue& Replayer::venue() const {
    if (!venue_) throw std::logic_error("Replayer: not initialised");
    return *venue_;
}

Venue& Replayer::venue_ref() {
    if (!venue_) throw std::logic_error("Replayer: not initialised");
    return *venue_;
}

void Replayer::fold(std::uint64_t value) {
    // Little-endian bytes built by shifts, so the hash doesn't depend on
    // the machine's byte order.
    for (int i = 0; i < 8; ++i) {
        hash_ ^= (value >> (8 * i)) & 0xFF;
        hash_ *= kFnvPrime;
    }
}

OrderId Replayer::allocate(std::size_t line) {
    if (next_internal_ == std::numeric_limits<OrderId>::max()) {
        throw ReplayError(line, "ran out of order ids");
    }
    return next_internal_++;
}

void Replayer::problem(std::size_t line) {
    if (!stats_.first_problem_line) stats_.first_problem_line = line;
}

// Counting shared by message 1 and every later message.
void Replayer::count(const Message& message, std::size_t line) {
    ++stats_.messages;
    ++stats_.by_type[static_cast<std::size_t>(message.type)];
    switch (message.type) {
    case EventType::HiddenExecution:
        add_volume(stats_.hidden_volume, message.size, line);
        break;
    case EventType::Cross:
        add_volume(stats_.cross_volume, message.size, line);
        break;
    case EventType::Halt:
        ++stats_.halts;
        break;
    default:
        break;
    }
}

void Replayer::check_time(Timestamp time, std::size_t line) {
    if (time < last_time_) throw ReplayError(line, "time goes backwards");
    last_time_ = time;
}

void Replayer::record(const Venue::Result& result, std::size_t line) {
    if (result.status != Venue::Status::Accepted) {
        ++stats_.venue_rejects;
        if (result.reject_reason) ++stats_.rejects_by_reason[*result.reject_reason];
        problem(line);
    }
    fold(static_cast<std::uint64_t>(result.status));
    fold(result.reject_reason ? 1 : 0);
    if (result.reject_reason) fold(static_cast<std::uint64_t>(*result.reject_reason));
    fold(result.trades.size());
    for (const Trade& t : result.trades) {
        fold(t.seq);
        fold(t.buy_order_id);
        fold(t.sell_order_id);
        fold(t.buy_account);
        fold(t.sell_account);
        fold(t.aggressor_order_id);
        fold_signed(t.price);
        fold(t.quantity);
    }
    fold(result.resting_quantity);
    fold(result.aggressor_cancelled_quantity);
    fold(result.self_trade_cancelled.size());
    for (const auto& c : result.self_trade_cancelled) {
        fold(c.order_id);
        fold(c.quantity);
    }
    fold(result.killed_accounts.size());
    for (AccountId a : result.killed_accounts) fold(a);
    fold(result.kill_cancelled.size());
    for (OrderId id : result.kill_cancelled) fold(id);
}

// Forgets an order that has left the book. `early` means the venue removed
// it before the feed said so, so later feed events for it are stale.
void Replayer::release(OrderId internal, bool early, std::optional<Quantity> feed_remaining) {
    if (venue_ref().book().contains(internal)) return;
    if (auto it = internal_to_feed_.find(internal); it != internal_to_feed_.end()) {
        if (early) removed_early_[it->second] = feed_remaining;
        feed_to_internal_.erase(it->second);
        internal_to_feed_.erase(it);
    }
    if (auto it = anonymous_by_id_.find(internal); it != anonymous_by_id_.end()) {
        auto queue = anonymous_.find(it->second);
        queue->second.erase(std::find(queue->second.begin(), queue->second.end(), internal));
        if (queue->second.empty()) anonymous_.erase(queue);
        anonymous_by_id_.erase(it);
    }
}

// After any venue result: forget every order that left the book, through a
// fill, a kill switch or self-trade prevention. Only `expected` left because
// the feed said so.
void Replayer::release_gone(const Venue::Result& result, std::optional<OrderId> expected) {
    // Cancels first: an order the feed expected to trade may also have been
    // cancelled in the same message, and then it left early.
    for (const auto& c : result.self_trade_cancelled) release(c.order_id, true, c.quantity);
    for (OrderId id : result.kill_cancelled) release(id, true);
    // Then fills. An order another fill removed had exactly what was filled
    // from it, and the feed still thinks that rests.
    std::map<OrderId, Quantity> filled;
    for (const Trade& t : result.trades) {
        filled[t.aggressor_order_id == t.buy_order_id ? t.sell_order_id : t.buy_order_id] += t.quantity;
    }
    for (const auto& [resting, quantity] : filled) release(resting, resting != expected, quantity);
}

// A stale event: the feed is still using an order we removed early. Retire
// the entry once the feed has nothing of it left.
void Replayer::retire_stale(const Message& message) {
    auto it = removed_early_.find(message.order_id);
    if (it == removed_early_.end()) return;
    if (message.type == EventType::Delete) {
        removed_early_.erase(it);
    } else if (it->second) {
        if (message.size >= *it->second) {
            removed_early_.erase(it);
        } else {
            *it->second -= message.size;
        }
    }
}

bool Replayer::out_of_view(Side side, Price price) const {
    if (side == Side::Buy) return view_worst_bid_ && price < *view_worst_bid_;
    return view_worst_ask_ && price > *view_worst_ask_;
}

void Replayer::set_view(const BookRow& row) {
    view_worst_bid_ = row.bids.size() == levels_ ? std::optional<Price>(row.bids.back().price) : std::nullopt;
    view_worst_ask_ = row.asks.size() == levels_ ? std::optional<Price>(row.asks.back().price) : std::nullopt;
}

// Sets prices to what the row shows. Normally only prices that have just
// come into view (after each message, before scoring, with the view still
// the previous row's); in repair mode, after a row disagreed, every price
// in view.
void Replayer::resync(const BookRow& row, Timestamp time, std::size_t line, bool whole_view) {
    std::vector<DepthChange> changes;
    collect_changes(Side::Sell, row.asks, whole_view, changes);
    collect_changes(Side::Buy, row.bids, whole_view, changes);
    Quantity& added = whole_view ? stats_.repair_added : stats_.resync_added;
    Quantity& trimmed = whole_view ? stats_.repair_trimmed : stats_.resync_trimmed;
    std::uint64_t& levels = whole_view ? stats_.levels_repaired : stats_.levels_resynced;
    levels += changes.size();
    for (const DepthChange& c : changes) resynced_prices_.insert({c.side, c.price});
    if (!changes.empty() && !whole_view) resynced_ = true;
    // Trims first, so that nothing added can cross what is about to go.
    for (const DepthChange& c : changes) {
        if (c.have > c.want) trim(c.side, c.price, c.have - c.want, time, line, trimmed);
    }
    for (const DepthChange& c : changes) {
        if (c.have < c.want) add_anonymous(c.side, c.price, c.want - c.have, time, line, added);
    }
}

void Replayer::collect_changes(Side side, const std::vector<Level>& now, bool whole_view,
                               std::vector<DepthChange>& out) const {
    const std::optional<Price> before = side == Side::Buy ? view_worst_bid_ : view_worst_ask_;
    const auto worse = [side](Price a, Price b) { return side == Side::Buy ? a < b : a > b; };
    const bool full = now.size() == levels_;
    if (!whole_view) {
        if (!before) return; // the whole side was in view, so the file missed nothing on it
        if (full && !worse(now.back().price, *before)) return; // the view didn't widen
    }
    // In range: within the new view (all of it if the side isn't full), and
    // unless repairing, beyond the old one.
    const auto past_end = [&](Price p) { return full && worse(p, now.back().price); };
    const auto in_range = [&](Price p) { return !past_end(p) && (whole_view || worse(p, *before)); };

    std::map<Price, std::pair<Quantity, Quantity>> depth; // price -> (ours, the row's)
    for (const Level& l : now) {
        if (in_range(l.price)) depth[l.price].second = l.size;
    }
    // Our levels, best first, until we're past the range or have them all.
    const OrderBook& book = venue().book();
    for (std::size_t n = levels_ * 2;; n *= 2) {
        const auto ours = side == Side::Buy ? book.bid_levels(n) : book.ask_levels(n);
        if (ours.size() == n && !past_end(ours.back().first)) continue;
        for (const auto& [price, quantity] : ours) {
            if (in_range(price)) depth[price].first = quantity;
        }
        break;
    }
    for (const auto& [price, d] : depth) {
        if (d.first != d.second) out.push_back({side, price, d.first, d.second});
    }
}

// Rests `quantity` more anonymous liquidity at the back of the price,
// leaving what already rests there where it is.
void Replayer::add_anonymous(Side side, Price price, Quantity quantity, Timestamp time, std::size_t line,
                             Quantity& added) {
    // Only possible once our book has diverged inside the view.
    if (crosses(side, price, venue_ref().book())) {
        ++stats_.resync_would_cross;
        problem(line);
        return;
    }
    const OrderId id = allocate(line);
    const auto result =
        venue_ref().submit({id, kPassive, side, OrderType::Limit, price, quantity, TimeInForce::GTC}, time);
    record(result, line);
    release_gone(result, std::nullopt);
    if (venue_ref().book().contains(id)) {
        anonymous_[{side, price}].push_back(id);
        anonymous_by_id_[id] = {side, price};
    }
    add_volume(added, quantity, line);
}

// Takes `excess` from the back of the queue at a price: which orders the
// file lost cancels for can't be known, so the latest go first. What is
// taken from a known order is remembered: if the feed later uses that
// order, the guess was wrong and the event is applied to the back of the
// queue instead (see `swap`).
void Replayer::trim(Side side, Price price, Quantity excess, Timestamp time, std::size_t line, Quantity& trimmed) {
    const std::vector<OrderId> queue = venue_ref().book().orders_at(side, price);
    for (auto it = queue.rbegin(); it != queue.rend() && excess > 0; ++it) {
        const Quantity resting = venue_ref().book().get_order(*it).quantity;
        const Quantity take = std::min(resting, excess);
        excess -= take;
        add_volume(trimmed, take, line);
        if (auto feed = internal_to_feed_.find(*it); feed != internal_to_feed_.end()) {
            Trimmed& t = trimmed_[feed->second];
            t.side = side;
            t.price = price;
            add_volume(t.quantity, take, line);
            if (take == resting) ++stats_.orders_trimmed;
        }
        if (take < resting) {
            record(venue_ref().reduce(*it, kPassive, resting - take, time), line);
        } else {
            record(venue_ref().cancel(*it, kPassive, time), line);
            release(*it, false);
        }
    }
}

// Takes `quantity` from the back of the queue at a price, for an event
// whose own order a trim already removed. Returns what it couldn't take.
Quantity Replayer::take_from_back(Side side, Price price, Quantity quantity, Timestamp time, std::size_t line) {
    const std::vector<OrderId> queue = venue_ref().book().orders_at(side, price);
    for (auto it = queue.rbegin(); it != queue.rend() && quantity > 0; ++it) {
        const Quantity resting = venue_ref().book().get_order(*it).quantity;
        const Quantity take = std::min(resting, quantity);
        quantity -= take;
        if (take < resting) {
            record(venue_ref().reduce(*it, kPassive, resting - take, time), line);
        } else {
            record(venue_ref().cancel(*it, kPassive, time), line);
            release(*it, false);
        }
    }
    return quantity;
}

// Uses up `quantity` of what a trim took from a feed order.
void Replayer::consume_trimmed(OrderId feed_id, Quantity quantity, bool forget) {
    auto it = trimmed_.find(feed_id);
    if (it == trimmed_.end()) return;
    if (forget || quantity >= it->second.quantity) {
        trimmed_.erase(it);
    } else {
        it->second.quantity -= quantity;
    }
}

Replayer::Target Replayer::resolve(const Message& message) const {
    if (auto it = feed_to_internal_.find(message.order_id); it != feed_to_internal_.end()) {
        return {TargetKind::Known, it->second};
    }
    if (trimmed_.count(message.order_id) != 0) return {TargetKind::Swapped};
    if (removed_early_.count(message.order_id) != 0) return {TargetKind::Stale};
    if (auto it = anonymous_.find({message.side, message.price}); it != anonymous_.end()) {
        // An execution takes the first in line; a cancel the last.
        return {TargetKind::Anonymous,
                message.type == EventType::VisibleExecution ? it->second.front() : it->second.back()};
    }
    // An unknown order we hold nothing for. That's expected only if it
    // could have rested, unseen, beyond what the previous row showed (and
    // then the file holds no messages for it). An execution also needs
    // nothing better resting on its side: price-time priority would have
    // filled that first.
    if (!out_of_view(message.side, message.price)) return {TargetKind::Contradicted};
    if (message.type == EventType::VisibleExecution) {
        const OrderBook& book = venue().book();
        const auto best = message.side == Side::Buy ? book.best_bid() : book.best_ask();
        if (best && (message.side == Side::Buy ? *best > message.price : *best < message.price)) {
            return {TargetKind::Contradicted};
        }
    }
    return {TargetKind::Unobservable};
}

void Replayer::initialise(const Message& first, const BookRow& row, std::size_t levels, std::size_t line) {
    if (venue_) throw std::logic_error("Replayer: already initialised");
    if (levels == 0 || row.asks.size() > levels || row.bids.size() > levels) {
        throw ReplayError(line, "orderbook row has more levels than the file");
    }
    levels_ = levels;
    count(first, line);
    last_time_ = first.time;
    set_view(row);
    // Row 1 already shows the effect of an execution in message 1; there's
    // nothing for our engine to decide.
    if (first.type == EventType::VisibleExecution) ++stats_.executions_in_first_message;

    // Row 1 is the book after message 1. Take a submitted order out of it,
    // so that order keeps its identity; any other message 1 refers to
    // orders from before the file, already reflected in row 1.
    std::map<std::pair<Side, Price>, Quantity> anonymous;
    for (const Level& l : row.asks) anonymous[{Side::Sell, l.price}] = l.size;
    for (const Level& l : row.bids) anonymous[{Side::Buy, l.price}] = l.size;
    bool rest_first = false;
    if (first.type == EventType::Submit) {
        auto it = anonymous.find({first.side, first.price});
        if (it != anonymous.end() && it->second >= first.size) {
            rest_first = true;
            it->second -= first.size;
            if (it->second == 0) anonymous.erase(it);
        } else if (it == anonymous.end() && out_of_view(first.side, first.price)) {
            rest_first = true; // rests deeper than the file shows
        } else {
            ++stats_.inconsistent;
            problem(line);
        }
    }

    // Reference price: the mid, else the one best price, else message 1's.
    // std::midpoint can't overflow, whatever the row holds.
    Price reference = first.price > 0 ? first.price : 1;
    if (!row.bids.empty() && !row.asks.empty()) {
        reference = std::midpoint(row.bids.front().price, row.asks.front().price);
    } else if (!row.bids.empty()) {
        reference = row.bids.front().price;
    } else if (!row.asks.empty()) {
        reference = row.asks.front().price;
    }
    reference = std::clamp(reference, -config_.max_abs_price, config_.max_abs_price);

    VenueConfig vc;
    vc.reference_seed = reference;
    vc.max_abs_price = config_.max_abs_price;
    venue_.emplace("LOBSTER", vc);
    const RiskLimits limits = replay_limits(config_.max_abs_price);
    venue_->register_account(kPassive, limits);
    venue_->register_account(kAggressor, limits);

    auto rest = [&](Side side, Price price, Quantity size) -> std::optional<OrderId> {
        const OrderId id = allocate(line);
        const auto result =
            venue_->submit({id, kPassive, side, OrderType::Limit, price, size, TimeInForce::GTC}, first.time);
        record(result, line);
        if (result.status != Venue::Status::Accepted) return std::nullopt;
        return id;
    };
    // Asks then bids, best first. Different prices, so the order between
    // levels doesn't matter for priority.
    for (Side side : {Side::Sell, Side::Buy}) {
        for (const Level& l : side == Side::Sell ? row.asks : row.bids) {
            auto it = anonymous.find({side, l.price});
            if (it == anonymous.end()) continue;
            if (auto id = rest(side, l.price, it->second)) {
                anonymous_[it->first].push_back(*id);
                anonymous_by_id_[*id] = it->first;
            }
        }
    }
    // The submitted order arrived last, so it goes behind any anonymous
    // liquidity at its price.
    if (rest_first) {
        if (auto id = rest(first.side, first.price, first.size)) {
            feed_to_internal_[first.order_id] = *id;
            internal_to_feed_[*id] = first.order_id;
        }
    }
}

void Replayer::apply(const Message& message, const BookRow& row, std::size_t line) {
    if (!venue_) throw std::logic_error("Replayer: not initialised");
    if (finished_) throw std::logic_error("Replayer: already finished");
    check_time(message.time, line);
    count(message, line);

    // A sweep is the visible executions one marketable order made: same
    // time, same resting side. Hidden executions can sit among them.
    const bool exec = message.type == EventType::VisibleExecution;
    const bool extends_sweep =
        sweep_ && sweep_->time == message.time &&
        ((exec && sweep_->side == message.side) || message.type == EventType::HiddenExecution);
    if (!extends_sweep) close_sweep();
    if (exec && !sweep_) {
        sweep_.emplace();
        sweep_->time = message.time;
        sweep_->side = message.side;
    }
    resynced_ = false;

    switch (message.type) {
    case EventType::Submit:
        submit(message, line);
        break;
    case EventType::PartialCancel:
    case EventType::Delete:
    case EventType::VisibleExecution: {
        Target target = resolve(message);
        // Within a sweep, an earlier fill may have taken this order in
        // place of the one its message named: LOBSTER doesn't list a
        // sweep's fills in queue order. Then this execution still happens.
        if (exec && (target.kind == TargetKind::Stale || target.kind == TargetKind::Contradicted ||
                     target.kind == TargetKind::Unobservable)) {
            if (auto it = sweep_->taken.find(message.order_id); it != sweep_->taken.end()) {
                target = {TargetKind::Known, it->second};
                retire_stale(message);
            } else if (auto a = sweep_->taken_anonymous.find({message.side, message.price});
                       a != sweep_->taken_anonymous.end() && !a->second.empty()) {
                target = {TargetKind::Anonymous, a->second.front()};
                a->second.erase(a->second.begin());
            }
        }
        // An unknown order we hold nothing for, at a price that has crossed
        // the window's edge: it was placed while out of view, and a resync
        // netted it against orders the file lost cancels for. Those still
        // rest, so this event comes off the back of the queue.
        if (target.kind == TargetKind::Contradicted && resynced_prices_.count({message.side, message.price}) != 0) {
            target = {TargetKind::Swapped};
        }
        switch (target.kind) {
        case TargetKind::Known:
        case TargetKind::Anonymous:
        case TargetKind::Swapped:
            if (target.kind == TargetKind::Swapped) {
                swap(message, line);
            } else if (exec) {
                execute(message, target, line);
            } else {
                cancel_part(message, target, message.type == EventType::Delete, line);
            }
            break;
        case TargetKind::Unobservable:
            ++(exec ? stats_.executions_unobservable : stats_.outside_known_depth);
            break;
        case TargetKind::Contradicted:
            ++(exec ? stats_.executions_contradicted : stats_.contradicted);
            problem(line);
            break;
        case TargetKind::Stale:
            ++(exec ? stats_.executions_stale : stats_.stale);
            problem(line);
            retire_stale(message);
            break;
        }
        break;
    }
    case EventType::HiddenExecution:
    case EventType::Cross:
    case EventType::Halt:
        break; // counted; no visible book change
    }
    resync(row, message.time, line, false);
    if (!score(row, line) && config_.repair) {
        ++stats_.rows_repaired;
        resync(row, message.time, line, true);
    }
    set_view(row);
}

void Replayer::submit(const Message& message, std::size_t line) {
    if (feed_to_internal_.count(message.order_id) != 0) {
        ++stats_.inconsistent; // the id is already resting
        problem(line);
        return;
    }
    removed_early_.erase(message.order_id); // the id is being reused
    trimmed_.erase(message.order_id);
    // Only possible once our book has diverged: LOBSTER logs a marketable
    // order as executions of the orders it hit, plus a submit for the rest.
    if (crosses(message.side, message.price, venue_ref().book())) {
        ++stats_.crossing_submits_skipped;
        problem(line);
        return;
    }
    // Nasdaq's queue follows its order reference numbers, which it hands
    // out in arrival order. Orders entered before the open reach the file
    // as submits after the open, behind orders with higher numbers that
    // they are really ahead of. Those known orders are taken out and sent
    // again behind this one, so the venue sees Nasdaq's queue order.
    std::vector<std::pair<OrderId, Quantity>> behind; // feed id, quantity, in queue order
    for (OrderId resting : venue_ref().book().orders_at(message.side, message.price)) {
        const auto feed = internal_to_feed_.find(resting);
        if (feed == internal_to_feed_.end() || feed->second < message.order_id) continue;
        behind.emplace_back(feed->second, venue_ref().book().get_order(resting).quantity);
        record(venue_ref().cancel(resting, kPassive, message.time), line);
        release(resting, false);
    }
    if (!behind.empty()) ++stats_.submits_requeued;
    rest_known(message.order_id, message.side, message.price, message.size, message.time, line);
    for (const auto& [feed, quantity] : behind) {
        rest_known(feed, message.side, message.price, quantity, message.time, line);
    }
}

void Replayer::rest_known(OrderId feed, Side side, Price price, Quantity quantity, Timestamp time,
                          std::size_t line) {
    const OrderId id = allocate(line);
    const auto result = venue_ref().submit({id, kPassive, side, OrderType::Limit, price, quantity, TimeInForce::GTC}, time);
    record(result, line);
    release_gone(result, std::nullopt);
    if (venue_ref().book().contains(id)) {
        feed_to_internal_[feed] = id;
        internal_to_feed_[id] = feed;
    }
}

void Replayer::cancel_part(const Message& message, const Target& target, bool is_delete, std::size_t line) {
    if (target.kind == TargetKind::Anonymous) {
        // Unknown orders at this price: take the size from the anonymous
        // orders, last first.
        const auto it = anonymous_.find({message.side, message.price});
        const std::vector<OrderId> queue(it->second.begin(), it->second.end());
        Quantity left = message.size;
        for (auto q = queue.rbegin(); q != queue.rend() && left > 0; ++q) {
            const Quantity resting = venue_ref().book().get_order(*q).quantity;
            const Quantity take = std::min(resting, left);
            left -= take;
            if (take < resting) {
                record(venue_ref().reduce(*q, kPassive, resting - take, message.time), line);
            } else {
                record(venue_ref().cancel(*q, kPassive, message.time), line);
                release(*q, false);
            }
        }
        if (left > 0 && resynced_prices_.count({message.side, message.price}) != 0) {
            // Near the window's edge: the rest is netted into known orders.
            const Quantity still = take_from_back(message.side, message.price, left, message.time, line);
            add_volume(stats_.resync_swapped, left - still, line);
            left = still;
        }
        if (left > 0) {
            ++stats_.inconsistent; // more than rests anonymously
            problem(line);
        }
        return;
    }

    const Order& order = venue_ref().book().get_order(target.internal);
    const Quantity remaining = order.quantity;
    // A known order must be where the message says. If not, our book and
    // the feed disagree about it, so leave it alone.
    if (order.side != message.side || order.price != message.price) {
        ++stats_.inconsistent;
        problem(line);
        return;
    }
    // A trim may have taken part of it already; the feed still counts that.
    // Whatever the feed removes beyond what rests shows the trim took from
    // the wrong order, so the excess comes off the back of the queue.
    const auto trimmed_it = trimmed_.find(message.order_id);
    const Quantity trimmed = trimmed_it == trimmed_.end() ? 0 : trimmed_it->second.quantity;

    if (!is_delete && message.size < remaining) {
        record(venue_ref().reduce(target.internal, kPassive, remaining - message.size, message.time), line);
        return;
    }
    // A delete removes all of it, whatever size LOBSTER reports; a partial
    // cancel of all of it or more only makes sense near the window's edge.
    // Once its price has crossed the window's edge, an order can have lost
    // size to events the file left out, and resyncs only ever saw the net
    // change at the price. Then sizes that don't add up are expected: what
    // the feed says rests is right, and the difference goes to or comes
    // from the back of the queue, as unknown liquidity.
    const bool window_touched = trimmed > 0 || resynced_prices_.count({message.side, message.price}) != 0;
    const Quantity short_by = is_delete && message.size < remaining ? remaining - message.size : 0;
    if (short_by > 0 && window_touched) {
        record(venue_ref().cancel(target.internal, kPassive, message.time), line);
        release(target.internal, false);
        add_anonymous(message.side, message.price, short_by, message.time, line, stats_.resync_restored);
        trimmed_.erase(message.order_id);
        return;
    }
    const Quantity excess = message.size > remaining ? message.size - remaining : 0;
    const bool fits = window_touched || (is_delete && message.size == remaining);
    if (!fits) {
        ++stats_.inconsistent;
        problem(line);
    }
    record(venue_ref().cancel(target.internal, kPassive, message.time), line);
    release(target.internal, false);
    if (fits && excess > 0) {
        const Quantity left = take_from_back(message.side, message.price, excess, message.time, line);
        add_volume(stats_.resync_swapped, excess - left, line);
    }
    // After a delete the feed is done with the order; after a partial
    // cancel it still holds what the trim took, less the excess.
    consume_trimmed(message.order_id, fits ? excess : trimmed, is_delete);
}

// An event for an order a trim removed entirely: the trim guessed wrong,
// the order is real, and what it took belonged to orders still resting.
// So the event comes off the back of the queue instead, and an execution
// can't be checked.
void Replayer::swap(const Message& message, std::size_t line) {
    if (message.type == EventType::VisibleExecution) ++stats_.executions_after_resync;
    const Quantity left = take_from_back(message.side, message.price, message.size, message.time, line);
    add_volume(stats_.resync_swapped, message.size - left, line);
    if (left > 0) {
        ++stats_.inconsistent;
        problem(line);
    }
    consume_trimmed(message.order_id, message.size, message.type == EventType::Delete);
}

void Replayer::execute(const Message& message, const Target& target, std::size_t line) {
    // Guessed: what a trim or the window's edge did to the named order can
    // make an otherwise right fill spill into the next order.
    bool guessed = trimmed_.count(message.order_id) != 0;
    if (target.kind == TargetKind::Known && venue_ref().book().contains(target.internal)) {
        const Order& order = venue_ref().book().get_order(target.internal);
        if (order.side != message.side || order.price != message.price) {
            ++stats_.executions_contradicted;
            problem(line);
            return;
        }
        if (message.size > order.quantity) {
            consume_trimmed(message.order_id, message.size - order.quantity, false);
            guessed = guessed || resynced_prices_.count({message.side, message.price}) != 0;
        }
    }

    const OrderId aggressor = allocate(line);
    const auto result =
        venue_ref().submit({aggressor, kAggressor, opposite(message.side), OrderType::Limit, message.price,
                            message.size, TimeInForce::IOC},
                           message.time);
    record(result, line);

    if (result.status != Venue::Status::Accepted) {
        ++stats_.executions_rejected; // record() has marked the problem
    } else {
        Sweep& s = *sweep_;
        const OrderId named = target.internal;
        s.fills.push_back({named, target.kind, line, guessed});
        if (named != 0) add_volume(s.named[named], message.size, line);
        for (const Trade& t : result.trades) {
            const OrderId resting = t.buy_order_id == aggressor ? t.sell_order_id : t.buy_order_id;
            add_volume(s.filled[resting], t.quantity, line);
            if (t.price != message.price) s.off_price.insert(resting);
            if (resting == named) continue;
            // Taken in place of the named order: a later fill in this sweep
            // may name it.
            if (auto f = internal_to_feed_.find(resting); f != internal_to_feed_.end()) {
                s.taken[f->second] = resting;
            } else if (auto a = anonymous_by_id_.find(resting); a != anonymous_by_id_.end()) {
                s.taken_anonymous[a->second].push_back(resting);
            }
        }
        tally_sweep();
    }
    release_gone(result, target.internal);
}

// Recounts the open sweep's executions: a fill agrees when, over the whole
// sweep, every order it names was filled by exactly what the sweep's
// messages say, at their prices.
void Replayer::tally_sweep() {
    Sweep& s = *sweep_;
    SweepTally now;
    for (const SweepFill& f : s.fills) {
        const bool exact = f.named != 0 && s.named[f.named] == s.filled[f.named] && s.off_price.count(f.named) == 0;
        if (exact) {
            ++(f.kind == TargetKind::Known ? now.agreed : now.unverifiable);
        } else if (f.guessed) {
            ++now.after_resync;
        } else {
            ++now.wrong;
            if (!now.first_wrong) now.first_wrong = f.line;
        }
    }
    stats_.executions_agreed = stats_.executions_agreed - s.counted.agreed + now.agreed;
    stats_.executions_unverifiable = stats_.executions_unverifiable - s.counted.unverifiable + now.unverifiable;
    stats_.executions_after_resync = stats_.executions_after_resync - s.counted.after_resync + now.after_resync;
    stats_.executions_wrong = stats_.executions_wrong - s.counted.wrong + now.wrong;
    s.counted = now;
}

// Ends the open sweep: its counts are final, and a wrong fill is a problem
// from the line of the first one.
void Replayer::close_sweep() {
    if (!sweep_) return;
    const Sweep& s = *sweep_;
    if (s.counted.first_wrong) {
        const std::size_t line = *s.counted.first_wrong;
        if (!stats_.first_wrong_fill_line) stats_.first_wrong_fill_line = line;
        if (!stats_.first_problem_line || line < *stats_.first_problem_line) {
            // Rows of this sweep from that line on were counted as before
            // any problem; they weren't.
            for (std::size_t row_line : s.prefix_rows) {
                if (row_line >= line) --stats_.rows_agreed_before_divergence;
            }
            stats_.first_problem_line = line;
        }
    }
    sweep_.reset();
}

bool Replayer::score(const BookRow& row, std::size_t line) {
    if (row.asks.size() > levels_ || row.bids.size() > levels_) {
        throw ReplayError(line, "orderbook row has more levels than the file");
    }
    ++stats_.rows_scored;
    const OrderBook& book = venue_ref().book();
    const auto asks = book.ask_levels(levels_);
    const auto bids = book.bid_levels(levels_);
    if (same_top(asks, row.asks) && same_top(bids, row.bids)) ++stats_.rows_top_agreed;
    if (same_levels(asks, row.asks) && same_levels(bids, row.bids)) {
        ++stats_.rows_agreed;
        if (resynced_) ++stats_.rows_agreed_after_resync;
        if (!stats_.first_problem_line) {
            ++stats_.rows_agreed_before_divergence;
            if (sweep_) sweep_->prefix_rows.push_back(line);
        }
        return true;
    }
    if (!stats_.first_divergent_line) stats_.first_divergent_line = line;
    problem(line);
    return false;
}

std::uint64_t Replayer::finish() {
    if (!venue_) throw std::logic_error("Replayer: not initialised");
    if (finished_) throw std::logic_error("Replayer: already finished");
    close_sweep();
    finished_ = true;
    // Final book: each side best price first, each level in queue order,
    // length-prefixed.
    for (Side side : {Side::Buy, Side::Sell}) {
        std::vector<Order> orders;
        venue_->book().for_each_order(side, [&](const Order& o) {
            orders.push_back(o);
            return true;
        });
        fold(orders.size());
        for (const Order& o : orders) {
            fold(o.id);
            fold(o.account);
            fold(static_cast<std::uint64_t>(o.side));
            fold_signed(o.price);
            fold(o.quantity);
            fold(o.seq);
        }
    }
    return hash_;
}

ReplayReport replay(std::istream& messages, std::istream& orderbook, ReplayConfig config) {
    MessageReader message_reader(messages);
    BookReader book_reader(orderbook);
    Message message;
    BookRow row;

    auto next_pair = [&]() {
        const bool has_message = message_reader.next(message);
        const bool has_row = book_reader.next(row);
        if (has_message != has_row) {
            const std::size_t line = std::max(message_reader.line(), book_reader.line());
            throw ReplayError(line, has_message ? "orderbook file ends before the message file"
                                                : "message file ends before the orderbook file");
        }
        return has_message;
    };

    if (!next_pair()) throw ReplayError(0, "empty files");
    Replayer replayer(config);
    replayer.initialise(message, row, book_reader.levels(), message_reader.line());
    while (next_pair()) {
        replayer.apply(message, row, message_reader.line());
    }

    ReplayReport report;
    report.levels = book_reader.levels();
    report.hash = replayer.finish();
    report.stats = replayer.stats();
    return report;
}

} // namespace fulcrum::lobster

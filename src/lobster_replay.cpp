#include "fulcrum/lobster_replay.hpp"

#include "fulcrum/checked_math.hpp"
#include "lobster_gone.hpp"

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

namespace detail {

std::vector<Gone> orders_gone(const Venue::Result& result, std::optional<OrderId> expected,
                              const std::function<bool(OrderId)>& named_all) {
    std::vector<Gone> gone;
    // Cancels first: an order the feed expected to trade may also have been
    // cancelled in the same message, and then it left early.
    for (const auto& c : result.self_trade_cancelled) gone.push_back({c.order_id, true, c.quantity});
    for (OrderId id : result.kill_cancelled) gone.push_back({id, true, std::nullopt});
    // Then fills. An order another fill removed had exactly what was filled
    // from it, and the feed still thinks that rests, unless the messages of
    // the same sweep named at least what the sweep filled from it.
    std::map<OrderId, Quantity> filled;
    for (const Trade& t : result.trades) {
        filled[t.aggressor_order_id == t.buy_order_id ? t.sell_order_id : t.buy_order_id] += t.quantity;
    }
    for (const auto& [resting, quantity] : filled) {
        gone.push_back({resting, resting != expected && !named_all(resting), quantity});
    }
    return gone;
}

} // namespace detail

bool fully_agreed(const ReplayStats& s) {
    return s.rows_agreed == s.rows_scored && s.executions_in_first_message == 0 && s.executions_wrong == 0 &&
           s.executions_after_resync == 0 &&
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
        exposed_.erase(it->second);
        feed_to_internal_.erase(it->second);
        internal_to_feed_.erase(it);
    }
    if (auto it = anonymous_by_id_.find(internal); it != anonymous_by_id_.end()) {
        exposed_anonymous_.erase(internal);
        auto queue = anonymous_.find(it->second);
        queue->second.erase(std::find(queue->second.begin(), queue->second.end(), internal));
        if (queue->second.empty()) anonymous_.erase(queue);
        anonymous_by_id_.erase(it);
    }
}

// After any venue result: forget every order that left the book, through a
// fill, a kill switch or self-trade prevention. Only `expected` left because
// the feed said so.
void Replayer::release_gone(const Venue::Result& result, std::optional<OrderId> expected, const Sweep* sweep) {
    const auto named_all = [sweep](OrderId resting) {
        if (sweep == nullptr) return false;
        const auto n = sweep->named.find(resting);
        const auto f = sweep->filled.find(resting);
        return n != sweep->named.end() && f != sweep->filled.end() && f->second <= n->second;
    };
    for (const detail::Gone& g : detail::orders_gone(result, expected, named_all)) release(g.id, g.early, g.quantity);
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

// After a message: the view becomes this row's. Known orders at prices
// that leave it can lose size to messages the file leaves out.
void Replayer::move_view(const BookRow& row) {
    const std::optional<Price> bid = view_worst_bid_, ask = view_worst_ask_;
    set_view(row);
    mark_exposed(Side::Buy, bid, view_worst_bid_);
    mark_exposed(Side::Sell, ask, view_worst_ask_);
}

void Replayer::mark_exposed(Side side, std::optional<Price> before, std::optional<Price> after) {
    if (!after) return; // the whole side is in view
    const auto worse = [side](Price a, Price b) { return side == Side::Buy ? a < b : a > b; };
    if (before && !worse(*before, *after)) return; // the view didn't narrow
    // Leaving view: beyond the new edge, and not beyond the old one.
    const auto leaving = [&](Price p) { return worse(p, *after) && (!before || !worse(p, *before)); };
    const OrderBook& book = venue().book();
    for (std::size_t n = levels_ * 2;; n *= 2) {
        const auto ours = side == Side::Buy ? book.bid_levels(n) : book.ask_levels(n);
        if (ours.size() == n && (!before || !worse(ours.back().first, *before))) continue;
        for (const auto& [price, quantity] : ours) {
            if (!leaving(price)) continue;
            for (OrderId id : book.orders_at(side, price)) {
                if (auto feed = internal_to_feed_.find(id); feed != internal_to_feed_.end()) {
                    exposed_.insert(feed->second);
                } else if (anonymous_by_id_.count(id) != 0) {
                    exposed_anonymous_.insert(id);
                }
            }
        }
        break;
    }
}

// Whether orders resting at a price can have lost size, or been joined,
// through messages the file left out: something resting there now was
// out of view.
bool Replayer::been_out_of_view(Side side, Price price) const {
    for (OrderId id : venue().book().orders_at(side, price)) {
        if (exposed_anonymous_.count(id) != 0) return true;
        if (auto feed = internal_to_feed_.find(id); feed != internal_to_feed_.end() && exposed_.count(feed->second) != 0) {
            return true;
        }
    }
    return false;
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
    rest_anonymous(side, price, quantity, time, line);
    add_volume(added, quantity, line);
}

std::optional<OrderId> Replayer::rest_anonymous(Side side, Price price, Quantity quantity, Timestamp time,
                                                std::size_t line) {
    const OrderId id = allocate(line);
    const auto result =
        venue_ref().submit({id, kPassive, side, OrderType::Limit, price, quantity, TimeInForce::GTC}, time);
    record(result, line);
    release_gone(result, std::nullopt);
    if (!venue_ref().book().contains(id)) return std::nullopt;
    anonymous_[{side, price}].push_back(id);
    anonymous_by_id_[id] = {side, price};
    return id;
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
// What it takes from a known order is remembered, as for a trim.
Quantity Replayer::take_from_back(Side side, Price price, Quantity quantity, Timestamp time, std::size_t line) {
    const std::vector<OrderId> queue = venue_ref().book().orders_at(side, price);
    for (auto it = queue.rbegin(); it != queue.rend() && quantity > 0; ++it) {
        const Quantity resting = venue_ref().book().get_order(*it).quantity;
        const Quantity take = std::min(resting, quantity);
        quantity -= take;
        if (auto feed = internal_to_feed_.find(*it); feed != internal_to_feed_.end()) {
            Trimmed& t = trimmed_[feed->second];
            t.side = side;
            t.price = price;
            add_volume(t.quantity, take, line);
        }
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
            feed_size_[first.order_id] = first.size;
            if (out_of_view(first.side, first.price)) exposed_.insert(first.order_id);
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
        // An unknown order we hold nothing for, at a price that has been out
        // of view: it was placed then, and netted against orders the file
        // lost cancels for, which still rest here. So this event comes off
        // the back of the queue.
        if (target.kind == TargetKind::Contradicted && been_out_of_view(message.side, message.price)) {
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
    if (auto it = feed_size_.find(message.order_id);
        it != feed_size_.end() && message.type != EventType::Submit && message.type != EventType::HiddenExecution &&
        message.type != EventType::Cross && message.type != EventType::Halt) {
        if (message.type == EventType::Delete) {
            feed_size_.erase(it);
        } else {
            it->second -= std::min(it->second, message.size);
            // Gone in the feed and gone here: nothing left to compare.
            const auto internal = feed_to_internal_.find(message.order_id);
            if (it->second == 0 &&
                (internal == feed_to_internal_.end() || !venue_ref().book().contains(internal->second))) {
                feed_size_.erase(it);
            }
        }
    }
    if (!config_.complete) resync(row, message.time, line, false);
    if (!score(row, line) && config_.repair) {
        ++stats_.rows_repaired;
        resync(row, message.time, line, true);
    }
    // A complete file keeps row 1's view: only orders from before the file
    // can rest unseen beyond it.
    if (!config_.complete) move_view(row);
}

void Replayer::submit(const Message& message, std::size_t line) {
    if (feed_to_internal_.count(message.order_id) != 0) {
        ++stats_.inconsistent; // the id is already resting
        problem(line);
        return;
    }
    removed_early_.erase(message.order_id); // the id is being reused
    trimmed_.erase(message.order_id);
    exposed_.erase(message.order_id);
    feed_size_[message.order_id] = message.size;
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
    // they are really ahead of. From the first of those on, everything at
    // the price (anonymous liquidity too) is taken out and sent again behind
    // this one, in the same order, so the venue sees Nasdaq's queue order.
    struct Behind {
        std::optional<OrderId> feed; // none: anonymous
        Quantity quantity;
        bool exposed;
    };
    std::vector<Behind> behind;
    bool moving = false;
    for (OrderId resting : venue_ref().book().orders_at(message.side, message.price)) {
        const auto feed = internal_to_feed_.find(resting);
        const bool known = feed != internal_to_feed_.end();
        if (known && feed->second > message.order_id) moving = true;
        if (!moving) continue;
        Behind b{std::nullopt, venue_ref().book().get_order(resting).quantity, false};
        if (known) {
            b.feed = feed->second;
            b.exposed = exposed_.count(feed->second) != 0;
        } else {
            b.exposed = exposed_anonymous_.count(resting) != 0;
        }
        behind.push_back(b);
        record(venue_ref().cancel(resting, kPassive, message.time), line);
        release(resting, false);
    }
    if (!behind.empty()) ++stats_.submits_requeued;
    rest_known(message.order_id, message.side, message.price, message.size, message.time, line);
    for (const Behind& b : behind) {
        if (b.feed) {
            rest_known(*b.feed, message.side, message.price, b.quantity, message.time, line);
            if (b.exposed) exposed_.insert(*b.feed);
        } else if (auto id = rest_anonymous(message.side, message.price, b.quantity, message.time, line);
                   id && b.exposed) {
            exposed_anonymous_.insert(*id);
        }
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
        if (left > 0 && been_out_of_view(message.side, message.price)) {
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
    // A delete for less than rests: the order lost the difference to
    // cancels the file left out, which is possible only if it rested out of
    // view or a guess cut it. What the feed says rests is right; the
    // difference, which a resync saw only netted with other changes at the
    // price, still rests behind as unknown liquidity.
    const bool exposed = exposed_.count(message.order_id) != 0;
    const Quantity short_by = is_delete && message.size < remaining ? remaining - message.size : 0;
    if (short_by > 0 && (exposed || trimmed > 0)) {
        record(venue_ref().cancel(target.internal, kPassive, message.time), line);
        release(target.internal, false);
        add_anonymous(message.side, message.price, short_by, message.time, line, stats_.resync_restored);
        trimmed_.erase(message.order_id);
        return;
    }
    // More than rests: only what a guess took from it, which belonged to an
    // order behind. A partial cancel of exactly what rests means the guess
    // took the rest.
    const Quantity excess = message.size > remaining ? message.size - remaining : 0;
    const bool fits = excess > 0 ? excess <= trimmed : (is_delete ? message.size == remaining : trimmed > 0);
    if (!fits) {
        ++stats_.inconsistent;
        problem(line);
    }
    record(venue_ref().cancel(target.internal, kPassive, message.time), line);
    release(target.internal, false);
    if (fits && excess > 0) {
        const Quantity left = take_from_back(message.side, message.price, excess, message.time, line);
        add_volume(stats_.resync_swapped, excess - left, line);
        if (left > 0) {
            ++stats_.inconsistent; // nothing left behind it to take the rest from
            problem(line);
        }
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
    // Guessed: what a trim or a take from the back did to the named order
    // can make an otherwise right fill spill into the next order.
    const bool guessed = trimmed_.count(message.order_id) != 0;
    if (target.kind == TargetKind::Known && venue_ref().book().contains(target.internal)) {
        const Order& order = venue_ref().book().get_order(target.internal);
        if (order.side != message.side || order.price != message.price) {
            ++stats_.executions_contradicted;
            problem(line);
            return;
        }
        if (message.size > order.quantity) {
            consume_trimmed(message.order_id, message.size - order.quantity, false);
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
            // may name it. If it rested out of view, the file may have
            // cancelled it unseen, and then this fill can't be judged.
            if (auto f = internal_to_feed_.find(resting); f != internal_to_feed_.end()) {
                s.taken[f->second] = resting;
                if (exposed_.count(f->second) != 0) s.fills.back().guessed = true;
            } else if (auto a = anonymous_by_id_.find(resting); a != anonymous_by_id_.end()) {
                s.taken_anonymous[a->second].push_back(resting);
                if (exposed_anonymous_.count(resting) != 0) s.fills.back().guessed = true;
            }
        }
        tally_sweep();
    }
    release_gone(result, target.internal, &*sweep_);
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
    // The sweep's messages say what each order it named has left. Where we
    // still hold more (an earlier guess left the wrong orders resting with
    // the right depth), the extra goes to orders a guess cut (realign).
    std::set<std::pair<Side, Price>> prices;
    for (const auto& entry : s.named) {
        if (auto a = anonymous_by_id_.find(entry.first); a != anonymous_by_id_.end()) {
            prices.insert(a->second);
        } else if (venue_ref().book().contains(entry.first)) {
            const Order& order = venue_ref().book().get_order(entry.first);
            prices.insert({order.side, order.price});
        }
    }
    for (const auto& [side, price] : prices) realign(side, price, s.time, s.fills.back().line);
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

// At a price where a guess cut known orders, the feed's own messages can
// show which orders we hold too much of (more than their messages leave
// them) and which too little (cut). The cut orders really rest, so size
// moves from the first to the second, keeping depth and queue order: the
// level is resubmitted in order from the first order that changes.
void Replayer::realign(Side side, Price price, Timestamp time, std::size_t line) {
    // A complete file has no guesses to repair: any difference is the
    // replay's own and stays visible.
    if (config_.complete) return;
    struct Slot {
        OrderId internal;
        std::optional<OrderId> feed;
        Quantity have;
        Quantity want;
        bool exposed;
    };
    std::vector<Slot> slots;
    Quantity surplus = 0, deficit = 0;
    for (OrderId id : venue_ref().book().orders_at(side, price)) {
        Slot slot{id, std::nullopt, venue_ref().book().get_order(id).quantity, 0, false};
        slot.want = slot.have;
        if (auto feed = internal_to_feed_.find(id); feed != internal_to_feed_.end()) {
            slot.feed = feed->second;
            slot.exposed = exposed_.count(feed->second) != 0;
            if (auto size = feed_size_.find(feed->second); size != feed_size_.end()) {
                if (slot.have > size->second) {
                    surplus += slot.have - size->second;
                } else if (slot.have < size->second && trimmed_.count(feed->second) != 0) {
                    deficit += std::min(size->second - slot.have, trimmed_.at(feed->second).quantity);
                }
            }
        } else {
            slot.exposed = exposed_anonymous_.count(id) != 0;
        }
        slots.push_back(slot);
    }
    const Quantity move = std::min(surplus, deficit);
    if (move == 0) return;
    add_volume(stats_.feed_size_corrected, move, line);
    // Orders held beyond their messages come down to what the messages leave
    // them: the messages can only overstate what an order holds. Cut orders
    // get back as much, front first.
    Quantity give = move;
    for (Slot& slot : slots) {
        if (!slot.feed) continue;
        const auto size = feed_size_.find(*slot.feed);
        if (size == feed_size_.end()) continue;
        if (slot.have > size->second) {
            slot.want = size->second;
        } else if (give > 0 && slot.have < size->second && trimmed_.count(*slot.feed) != 0) {
            const Quantity g = std::min({give, size->second - slot.have, trimmed_.at(*slot.feed).quantity});
            slot.want += g;
            give -= g;
            consume_trimmed(*slot.feed, g, false);
        }
    }
    // Resubmit from the first slot that changes; a slot that grows has to.
    std::size_t first = 0;
    while (first < slots.size() && slots[first].want == slots[first].have) ++first;
    for (std::size_t i = first; i < slots.size(); ++i) {
        record(venue_ref().cancel(slots[i].internal, kPassive, time), line);
        release(slots[i].internal, false);
    }
    for (std::size_t i = first; i < slots.size(); ++i) {
        const Slot& slot = slots[i];
        if (slot.want == 0) {
            if (slot.feed) feed_size_.erase(*slot.feed);
            continue;
        }
        if (slot.feed) {
            rest_known(*slot.feed, side, price, slot.want, time, line);
            if (slot.exposed) exposed_.insert(*slot.feed);
        } else if (auto id = rest_anonymous(side, price, slot.want, time, line); id && slot.exposed) {
            exposed_anonymous_.insert(*id);
        }
    }
    // The rest of what they held belongs to someone, but not to them and not
    // to a cut order: unknown liquidity at the back, marked as having been
    // out of view, so a fill that takes it is not judged.
    if (surplus > move) {
        if (auto id = rest_anonymous(side, price, surplus - move, time, line)) exposed_anonymous_.insert(*id);
    }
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

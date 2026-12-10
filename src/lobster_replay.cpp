#include "fulcrum/lobster_replay.hpp"

#include "fulcrum/checked_math.hpp"

#include <algorithm>
#include <limits>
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

} // namespace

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

void Replayer::count(const Message& message) {
    ++stats_.messages;
    ++stats_.by_type[static_cast<std::size_t>(message.type)];
}

void Replayer::check_time(Timestamp time, std::size_t line) {
    if (time < last_time_) throw ReplayError(line, "time goes backwards");
    last_time_ = time;
}

void Replayer::record(const Venue::Result& result) {
    if (result.status != Venue::Status::Accepted) {
        ++stats_.venue_rejects;
        if (result.reject_reason) ++stats_.rejects_by_reason[*result.reject_reason];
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
    fold(result.kill_cancelled.size());
}

void Replayer::release_if_gone(OrderId internal) {
    if (venue_ref().book().contains(internal)) return;
    if (auto it = internal_to_feed_.find(internal); it != internal_to_feed_.end()) {
        feed_to_internal_.erase(it->second);
        internal_to_feed_.erase(it);
    }
    if (auto it = anonymous_by_id_.find(internal); it != anonymous_by_id_.end()) {
        anonymous_.erase(it->second);
        anonymous_by_id_.erase(it);
    }
}

// After a message that traded: forget every order that left the book. A
// known order removed by a fill other than the one expected is remembered,
// so later events for it are reported as stale instead of being applied
// to anonymous liquidity.
void Replayer::release_gone(const Venue::Result& result, std::optional<OrderId> expected) {
    for (const Trade& t : result.trades) {
        const OrderId resting = t.aggressor_order_id == t.buy_order_id ? t.sell_order_id : t.buy_order_id;
        if (resting != expected && !venue_ref().book().contains(resting)) {
            if (auto it = internal_to_feed_.find(resting); it != internal_to_feed_.end()) {
                removed_by_wrong_fill_.insert(it->second);
            }
        }
        release_if_gone(resting);
    }
}

Replayer::Target Replayer::resolve(const Message& message) const {
    if (auto it = feed_to_internal_.find(message.order_id); it != feed_to_internal_.end()) {
        return {TargetKind::Known, it->second};
    }
    if (removed_by_wrong_fill_.count(message.order_id) != 0) return {TargetKind::Stale};
    if (auto it = anonymous_.find({message.side, message.price}); it != anonymous_.end()) {
        return {TargetKind::Anonymous, it->second};
    }
    return {TargetKind::Outside};
}

void Replayer::initialise(const Message& first, const BookRow& row, std::size_t levels, std::size_t line) {
    if (venue_) throw std::logic_error("Replayer: already initialised");
    if (levels == 0 || row.asks.size() > levels || row.bids.size() > levels) {
        throw ReplayError(line, "orderbook row has more levels than the file");
    }
    levels_ = levels;
    count(first);
    last_time_ = first.time;

    // Row 1 is the book after message 1. Take a submitted order out of it,
    // so that order keeps its identity; any other message 1 refers to
    // orders from before the file, already reflected in row 1.
    std::map<std::pair<Side, Price>, Quantity> anonymous;
    for (const Level& l : row.asks) anonymous[{Side::Sell, l.price}] = l.size;
    for (const Level& l : row.bids) anonymous[{Side::Buy, l.price}] = l.size;
    bool rest_first = false;
    if (first.type == EventType::Submit) {
        auto it = anonymous.find({first.side, first.price});
        // A full side whose worst level is better than the order's price:
        // the order rests deeper than the file shows.
        const std::vector<Level>& side = first.side == Side::Buy ? row.bids : row.asks;
        const bool beyond_view = side.size() == levels && (first.side == Side::Buy ? first.price < side.back().price
                                                                                   : first.price > side.back().price);
        if (it != anonymous.end() && it->second >= first.size) {
            rest_first = true;
            it->second -= first.size;
            if (it->second == 0) anonymous.erase(it);
        } else if (it == anonymous.end() && beyond_view) {
            rest_first = true;
        } else {
            ++stats_.inconsistent;
        }
    }

    // Reference price: the mid, else the one best price, else message 1's.
    Price reference = first.price > 0 ? first.price : 1;
    if (!row.bids.empty() && !row.asks.empty()) {
        const Price bid = row.bids.front().price;
        reference = bid + (row.asks.front().price - bid) / 2;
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
        record(result);
        if (result.status != Venue::Status::Accepted) return std::nullopt;
        return id;
    };
    // Asks then bids, best first. Different prices, so the order between
    // levels doesn't matter for priority.
    for (const Level& l : row.asks) {
        auto it = anonymous.find({Side::Sell, l.price});
        if (it == anonymous.end()) continue;
        if (auto id = rest(Side::Sell, l.price, it->second)) {
            anonymous_[it->first] = *id;
            anonymous_by_id_[*id] = it->first;
        }
    }
    for (const Level& l : row.bids) {
        auto it = anonymous.find({Side::Buy, l.price});
        if (it == anonymous.end()) continue;
        if (auto id = rest(Side::Buy, l.price, it->second)) {
            anonymous_[it->first] = *id;
            anonymous_by_id_[*id] = it->first;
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
    count(message);

    switch (message.type) {
    case EventType::Submit:
        submit(message, line);
        break;
    case EventType::PartialCancel:
    case EventType::Delete:
    case EventType::VisibleExecution: {
        const Target target = resolve(message);
        if (target.kind == TargetKind::Outside) {
            ++stats_.outside_known_depth;
        } else if (target.kind == TargetKind::Stale) {
            ++stats_.stale_after_wrong_fill;
        } else if (message.type == EventType::VisibleExecution) {
            execute(message, target, line);
        } else {
            cancel_part(message, target, message.type == EventType::Delete);
        }
        break;
    }
    case EventType::HiddenExecution:
        stats_.hidden_volume += message.size;
        break;
    case EventType::Cross:
        stats_.cross_volume += message.size;
        break;
    case EventType::Halt:
        ++stats_.halts;
        break;
    }
    score(row, line);
}

void Replayer::submit(const Message& message, std::size_t line) {
    if (feed_to_internal_.count(message.order_id) != 0) {
        ++stats_.inconsistent; // the id is already resting
        return;
    }
    // Only possible once our book has diverged: LOBSTER logs a marketable
    // order as executions of the orders it hit, plus a submit for the rest.
    if (crosses(message.side, message.price, venue_ref().book())) {
        ++stats_.crossing_submits_skipped;
        return;
    }
    removed_by_wrong_fill_.erase(message.order_id);
    const OrderId id = allocate(line);
    const auto result = venue_ref().submit(
        {id, kPassive, message.side, OrderType::Limit, message.price, message.size, TimeInForce::GTC}, message.time);
    record(result);
    release_gone(result, std::nullopt);
    if (venue_ref().book().contains(id)) {
        feed_to_internal_[message.order_id] = id;
        internal_to_feed_[id] = message.order_id;
    }
}

void Replayer::cancel_part(const Message& message, const Target& target, bool is_delete) {
    const Order& order = venue_ref().book().get_order(target.internal);
    const Quantity remaining = order.quantity;
    const bool known = target.kind == TargetKind::Known;
    if (known && order.price != message.price) ++stats_.inconsistent;

    // A delete of a known order removes all of it, whatever size LOBSTER
    // reports. Anything else takes the reported size: a partial cancel of
    // a known order, or any cancel of anonymous liquidity.
    if (known && is_delete) {
        if (message.size != remaining) ++stats_.inconsistent;
    } else if (message.size < remaining) {
        const auto result = venue_ref().reduce(target.internal, kPassive, remaining - message.size, message.time);
        record(result);
        return;
    } else if (message.size > remaining || (known && !is_delete)) {
        // More than is resting, or a partial cancel of everything.
        ++stats_.inconsistent;
    }
    const auto result = venue_ref().cancel(target.internal, kPassive, message.time);
    record(result);
    release_if_gone(target.internal);
}

void Replayer::execute(const Message& message, const Target& target, std::size_t line) {
    const OrderId aggressor = allocate(line);
    const auto result =
        venue_ref().submit({aggressor, kAggressor, opposite(message.side), OrderType::Limit, message.price,
                            message.size, TimeInForce::IOC},
                           message.time);
    record(result);

    bool exact = false;
    if (result.status == Venue::Status::Accepted && result.trades.size() == 1) {
        const Trade& t = result.trades.front();
        const OrderId resting = t.buy_order_id == aggressor ? t.sell_order_id : t.buy_order_id;
        exact = resting == target.internal && t.price == message.price && t.quantity == message.size;
    }
    if (exact) {
        ++(target.kind == TargetKind::Known ? stats_.executions_agreed : stats_.executions_unverifiable);
    } else {
        ++stats_.executions_wrong;
        if (!stats_.first_wrong_fill_line) stats_.first_wrong_fill_line = line;
    }
    release_gone(result, target.internal);
}

void Replayer::score(const BookRow& row, std::size_t line) {
    if (row.asks.size() > levels_ || row.bids.size() > levels_) {
        throw ReplayError(line, "orderbook row has more levels than the file");
    }
    ++stats_.rows_scored;
    const OrderBook& book = venue_ref().book();
    if (same_levels(book.ask_levels(levels_), row.asks) && same_levels(book.bid_levels(levels_), row.bids)) {
        ++stats_.rows_agreed;
        if (!stats_.first_divergent_line) ++stats_.rows_agreed_before_divergence;
    } else if (!stats_.first_divergent_line) {
        stats_.first_divergent_line = line;
    }
}

std::uint64_t Replayer::finish() {
    if (!venue_) throw std::logic_error("Replayer: not initialised");
    if (finished_) throw std::logic_error("Replayer: already finished");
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

#include "fulcrum/broker/broker_adapter.hpp"

#include "fulcrum/broker/decimal.hpp"
#include "fulcrum/broker/journal.hpp"
#include "fulcrum/checked_math.hpp"

#include <algorithm>
#include <limits>
#include <stdexcept>

namespace fulcrum::broker {

namespace {

// As in Venue: partial closes in PositionKeeper compute r × c with
// |r| < |P| and c <= |P|, so positions stay below 2^31.
constexpr std::int64_t kMaxPositionLimit = std::int64_t{1} << 31;

Quantity saturating_add(Quantity a, Quantity b) {
    return b > std::numeric_limits<Quantity>::max() - a ? std::numeric_limits<Quantity>::max() : a + b;
}

} // namespace

const char* to_string(Refusal refusal) {
    switch (refusal) {
        case Refusal::NotStarted:   return "NotStarted";
        case Refusal::Halted:       return "Halted";
        case Refusal::Unreconciled: return "Unreconciled";
        case Refusal::DuplicateId:  return "DuplicateId";
        case Refusal::ZeroQuantity: return "ZeroQuantity";
        case Refusal::MarketOrder:  return "MarketOrder";
        case Refusal::FillOrKill:   return "FillOrKill";
        case Refusal::IllegalPrice: return "IllegalPrice";
        case Refusal::UnknownOrder: return "UnknownOrder";
    }
    return "Unknown";
}

const char* to_string(BrokerAdapter::OrderState state) {
    switch (state) {
        case BrokerAdapter::OrderState::AwaitingOriginal: return "AwaitingOriginal";
        case BrokerAdapter::OrderState::Unknown:          return "Unknown";
        case BrokerAdapter::OrderState::Working:          return "Working";
        case BrokerAdapter::OrderState::Done:             return "Done";
        case BrokerAdapter::OrderState::Rejected:         return "Rejected";
        case BrokerAdapter::OrderState::NotSent:          return "NotSent";
    }
    return "Unknown";
}

const char* to_string(BrokerAdapter::SubmitOutcome::Status status) {
    using S = BrokerAdapter::SubmitOutcome::Status;
    switch (status) {
        case S::Sent:           return "Sent";
        case S::Queued:         return "Queued";
        case S::Refused:        return "Refused";
        case S::RiskRejected:   return "RiskRejected";
        case S::BrokerRejected: return "BrokerRejected";
        case S::Ambiguous:      return "Ambiguous";
    }
    return "Unknown";
}

BrokerAdapter::BrokerAdapter(AdapterConfig config, BrokerGateway& gateway, Journal* journal)
    : config_(std::move(config)), gateway_(gateway), journal_(journal) {
    if (config_.max_abs_price <= 0 || config_.max_abs_price > checked::kMax / 4) {
        throw std::invalid_argument("BrokerAdapter: max_abs_price must be in (0, int64 max / 4]");
    }
    if (config_.symbol.empty()) throw std::invalid_argument("BrokerAdapter: symbol is required");
    const std::int64_t max_position = std::max(config_.limits.max_long, config_.limits.max_short);
    if (max_position > kMaxPositionLimit ||
        (max_position > 0 && max_position > (checked::kMax / 4) / config_.max_abs_price)) {
        throw std::invalid_argument("BrokerAdapter: position limits too large for max_abs_price");
    }
    if (config_.unknown_grace <= 0) throw std::invalid_argument("BrokerAdapter: unknown_grace must be positive");
    risk_.register_account(config_.account, config_.limits); // validates positivity
    record({{"kind", "config"}, {"config", to_json(config_)}});
}

// ---------------------------------------------------------------- inputs

bool BrokerAdapter::start(Timestamp now) {
    advance_clock(now);
    record(journal_detail::input("start", now));
    if (started_) return true;
    if (ever_started_ || !orders_.empty() || fills_applied_ != 0 || !fill_cursor_.empty()) {
        start_failure_ = "the adapter already has history: use reconcile()";
        return false;
    }
    const Baseline b = call_baseline();
    if (b.outcome != Outcome::Ok) {
        start_failure_ = "the broker's position and open orders could not be read";
        return false;
    }
    if (b.position != 0 || !b.open_orders.empty()) {
        start_failure_ = "the broker shows position " + std::to_string(b.position) + " and " +
                         std::to_string(b.open_orders.size()) + " open orders for " + config_.symbol +
                         "; start flat with none open";
        return false;
    }
    fill_cursor_ = b.last_fill_id;
    started_ = true;
    ever_started_ = true;
    start_failure_.clear();
    return true;
}

bool BrokerAdapter::reconcile(Timestamp now) {
    advance_clock(now);
    record(journal_detail::input("reconcile", now));
    started_ = false;
    if (!sync()) {
        start_failure_ = any_unknown() ? "a submit without an answer could not be settled yet"
                                       : "fills or order statuses could not all be read";
        return false;
    }
    const Baseline b = call_baseline();
    if (b.outcome != Outcome::Ok) {
        start_failure_ = "the broker's position and open orders could not be read";
        return false;
    }
    if (b.last_fill_id != fill_cursor_) {
        start_failure_ = "the broker has fills the adapter has not read yet (newest " + b.last_fill_id +
                         ", read to " + fill_cursor_ + "); retry";
        return false;
    }
    const std::int64_t position = positions_.position(config_.account);
    if (b.position != position) {
        start_failure_ = "the broker shows position " + std::to_string(b.position) + "; the adapter has " +
                         std::to_string(position);
        return false;
    }
    // The same open orders, one for one.
    std::size_t matched = 0;
    for (const auto& [id, order] : orders_) {
        if (!live(order) || order.broker_terminal) continue;
        const auto it = std::find_if(b.open_orders.begin(), b.open_orders.end(), [&](const OrderReport& r) {
            return r.client_order_id == order.client_order_id;
        });
        if (it == b.open_orders.end() || it->broker_order_id != order.broker_order_id || it->side != order.side ||
            it->quantity != order.quantity || it->filled_quantity != order.broker_filled) {
            start_failure_ = "order " + order.client_order_id + " is not open at the broker as the adapter has it";
            return false;
        }
        ++matched;
    }
    if (matched != b.open_orders.size()) {
        start_failure_ = "the broker shows " + std::to_string(b.open_orders.size()) + " open orders for " +
                         config_.symbol + "; the adapter has " + std::to_string(matched);
        return false;
    }
    started_ = true;
    ever_started_ = true;
    start_failure_.clear();
    send_cancels();  // nothing went out while unverified; cancels first,
    finish_orders(); // then replacements held while not started
    return true;
}

void BrokerAdapter::require_reconcile() {
    record(journal_detail::input("require_reconcile", last_timestamp_.value_or(0)));
    started_ = false;
    start_failure_ = "restored from a journal: reconcile() first";
}

BrokerAdapter::SubmitOutcome BrokerAdapter::submit(OrderId id, Side side, OrderType type, Price limit_price,
                                                   Quantity quantity, TimeInForce time_in_force, Timestamp now) {
    advance_clock(now);
    {
        nlohmann::json in = journal_detail::input("submit", now);
        in["id"] = id;
        in["side"] = journal_detail::side(side);
        in["type"] = type == OrderType::Market ? "market" : "limit";
        in["price"] = limit_price;
        in["qty"] = quantity;
        in["tif"] = journal_detail::tif(time_in_force);
        record(std::move(in));
    }
    SubmitOutcome outcome;
    if (auto refusal = local_refusal(id, type, limit_price, quantity, time_in_force)) {
        outcome.refusal = refusal;
        return outcome;
    }
    if (limit_price > config_.max_abs_price) {
        outcome.status = SubmitOutcome::Status::RiskRejected;
        outcome.risk_reason = RejectReason::PriceOutOfRange;
        return outcome;
    }
    settle_unknown();
    if (!any_unknown() && fills_behind_) read_fills(); // fills that waited, or a feed that was down
    if (halted_) { // what was just read may have halted it
        outcome.refusal = Refusal::Halted;
        return outcome;
    }
    if (any_unknown() || fills_behind_) {
        outcome.refusal = Refusal::Unreconciled;
        return outcome;
    }
    const RiskEngine::Order risk_order{config_.account, side, OrderType::Limit, limit_price, quantity};
    if (auto reason = risk_.check(risk_order, now, snapshot())) {
        outcome.status = SubmitOutcome::Status::RiskRejected;
        outcome.risk_reason = reason;
        return outcome;
    }

    TrackedOrder order;
    order.id = id;
    order.client_order_id = config_.client_id_prefix + std::to_string(id);
    order.side = side;
    order.limit_price = limit_price;
    order.quantity = quantity;
    order.time_in_force = time_in_force;
    used_ids_.insert(id);
    TrackedOrder& stored = orders_.emplace(id, std::move(order)).first->second;
    send(stored, &outcome);
    return outcome;
}

BrokerAdapter::SubmitOutcome BrokerAdapter::replace(OrderId id, OrderId new_id, Price new_price,
                                                    Quantity new_quantity, Timestamp now) {
    advance_clock(now);
    {
        nlohmann::json in = journal_detail::input("replace", now);
        in["id"] = id;
        in["new_id"] = new_id;
        in["price"] = new_price;
        in["qty"] = new_quantity;
        record(std::move(in));
    }
    SubmitOutcome outcome;
    auto it = orders_.find(id);
    if (it == orders_.end() || it->second.state != OrderState::Working || it->second.broker_terminal ||
        it->second.cancel_wanted || it->second.replacement) {
        outcome.refusal = Refusal::UnknownOrder;
        return outcome;
    }
    TrackedOrder& original = it->second;
    if (auto refusal =
            local_refusal(new_id, OrderType::Limit, new_price, new_quantity, original.time_in_force)) {
        outcome.refusal = refusal;
        return outcome;
    }
    if (new_price > config_.max_abs_price) {
        outcome.status = SubmitOutcome::Status::RiskRejected;
        outcome.risk_reason = RejectReason::PriceOutOfRange;
        return outcome;
    }
    settle_unknown();
    if (!any_unknown() && fills_behind_) read_fills(); // fills that waited, or a feed that was down
    if (halted_) { // what was just read may have halted it
        outcome.refusal = Refusal::Halted;
        return outcome;
    }
    if (any_unknown() || fills_behind_) {
        outcome.refusal = Refusal::Unreconciled;
        return outcome;
    }
    // new_quantity is the new total for the chain: what the original and
    // the orders it replaced filled comes off. The original stays in the
    // snapshot's open quantity: both are reserved until the broker
    // confirms the original was canceled.
    const Quantity filled = saturating_add(original.prior_filled, original.booked);
    if (new_quantity > filled) {
        const RiskEngine::Order risk_order{config_.account, original.side, OrderType::Limit, new_price,
                                           new_quantity - filled};
        if (auto reason = risk_.check(risk_order, now, snapshot())) {
            outcome.status = SubmitOutcome::Status::RiskRejected;
            outcome.risk_reason = reason;
            return outcome;
        }
    }

    TrackedOrder replacement;
    replacement.id = new_id;
    replacement.client_order_id = config_.client_id_prefix + std::to_string(new_id);
    replacement.side = original.side;
    replacement.limit_price = new_price;
    replacement.quantity = new_quantity;
    replacement.time_in_force = original.time_in_force;
    replacement.state = OrderState::AwaitingOriginal;
    replacement.replaces = id;
    used_ids_.insert(new_id);
    orders_.emplace(new_id, std::move(replacement));
    original.replacement = new_id;
    original.cancel_wanted = true;
    send_cancels();
    finish_orders();
    outcome.status = SubmitOutcome::Status::Queued;
    return outcome;
}

bool BrokerAdapter::cancel(OrderId id, Timestamp now) {
    advance_clock(now);
    {
        nlohmann::json in = journal_detail::input("cancel", now);
        in["id"] = id;
        record(std::move(in));
    }
    auto it = orders_.find(id);
    if (it == orders_.end()) return false;
    TrackedOrder& order = it->second;
    if (order.state == OrderState::AwaitingOriginal) {
        order.state = OrderState::NotSent;
        orders_.at(*order.replaces).replacement.reset();
        return true;
    }
    if (!live(order) || order.broker_terminal) return false;
    order.cancel_wanted = true;
    send_cancels();
    return true;
}

void BrokerAdapter::update_quote(Price bid, Price ask, Timestamp now) {
    if (bid <= 0 || ask <= bid || ask > config_.max_abs_price) {
        throw std::invalid_argument("BrokerAdapter::update_quote: need 0 < bid < ask <= max_abs_price");
    }
    advance_clock(now);
    nlohmann::json in = journal_detail::input("quote", now);
    in["bid"] = bid;
    in["ask"] = ask;
    record(std::move(in));
    quote_ = Quote{bid, ask};
}

void BrokerAdapter::poll(Timestamp now) {
    advance_clock(now);
    record(journal_detail::input("poll", now));
    if (!started_) return;
    sync();
}

void BrokerAdapter::engage_kill_switch(Timestamp now) {
    advance_clock(now);
    record(journal_detail::input("kill", now));
    engage_kill_switch_internal();
}

bool BrokerAdapter::disengage_kill_switch(Timestamp now) {
    advance_clock(now);
    record(journal_detail::input("unkill", now));
    if (unexplained_acknowledged_ < unexplained_fills_.size()) return false;
    risk_.disengage_kill_switch(config_.account);
    return true;
}

bool BrokerAdapter::release_unknown(OrderId id, Timestamp now) {
    advance_clock(now);
    nlohmann::json in = journal_detail::input("release_unknown", now);
    in["id"] = id;
    record(std::move(in));
    const auto it = orders_.find(id);
    if (it == orders_.end() || it->second.state != OrderState::Unknown) return false;
    TrackedOrder& order = it->second;
    if (now - order.sent_at < config_.unknown_grace) return false;
    // One more look, now: found means it settles as usual; only a definite
    // "no such order" lets the operator's release through. This call only
    // looks: cancels it makes wanted (a mismatched report engages the kill
    // switch) go out on the next poll.
    const LookupResponse r = call_lookup(order.client_order_id);
    if (r.outcome == Outcome::Ok && r.report) {
        lookup_only_ = true;
        apply_report(order, *r.report);
        lookup_only_ = false;
        return false;
    }
    if (r.outcome != Outcome::Rejected) return false;
    order.state = OrderState::Rejected;
    ++released_unknowns_;
    // If it did reach the broker, its fills may already be in the feed:
    // read the feed before any new order is let through.
    fills_behind_ = true;
    return true;
}

bool BrokerAdapter::acknowledge_unexplained_fills(std::size_t count, Timestamp now) {
    advance_clock(now);
    nlohmann::json in = journal_detail::input("ack_unexplained", now);
    in["count"] = count;
    record(std::move(in));
    if (count > unexplained_fills_.size()) return false;
    unexplained_acknowledged_ = std::max(unexplained_acknowledged_, count);
    return true;
}

// ---------------------------------------------------------------- queries

BrokerAdapter::State BrokerAdapter::state() const {
    State s;
    s.started = started_;
    s.halted = halted_;
    s.kill_switch = risk_.kill_switch_engaged(config_.account);
    s.fill_cursor = fill_cursor_;
    for (const auto& [id, order] : orders_) s.orders.push_back(order);
    s.position = positions_.position(config_.account);
    s.cost_basis = positions_.cost_basis(config_.account);
    s.realized = positions_.realized_pnl(config_.account);
    const RiskEngine::Snapshot snap = snapshot();
    s.open_buy = snap.open_buy;
    s.open_sell = snap.open_sell;
    s.last_fill_price = last_fill_price_;
    s.quote = quote_;
    s.unexplained_fills = unexplained_fills_;
    s.unexplained_acknowledged = unexplained_acknowledged_;
    s.unbooked_fills = unbooked_fills_;
    s.last_timestamp = last_timestamp_;
    s.fills_applied = fills_applied_;
    s.fills_behind = fills_behind_;
    s.ever_started = ever_started_;
    s.mismatched_reports = mismatched_reports_;
    s.released_unknowns = released_unknowns_;
    return s;
}

const BrokerAdapter::TrackedOrder* BrokerAdapter::find(OrderId id) const {
    auto it = orders_.find(id);
    return it == orders_.end() ? nullptr : &it->second;
}

// ---------------------------------------------------------------- helpers

void BrokerAdapter::advance_clock(Timestamp now) {
    if (last_timestamp_ && now < *last_timestamp_) {
        throw std::invalid_argument("BrokerAdapter: timestamp went backwards");
    }
    last_timestamp_ = now;
}

std::optional<Refusal> BrokerAdapter::local_refusal(OrderId id, OrderType type, Price price, Quantity quantity,
                                                    TimeInForce tif) const {
    if (halted_) return Refusal::Halted;
    if (!started_) return Refusal::NotStarted;
    if (used_ids_.count(id) != 0) return Refusal::DuplicateId;
    if (quantity == 0) return Refusal::ZeroQuantity;
    if (type == OrderType::Market) return Refusal::MarketOrder;
    if (tif == TimeInForce::FOK) return Refusal::FillOrKill;
    if (!decimal::is_legal_equity_limit(price)) return Refusal::IllegalPrice;
    return std::nullopt;
}

std::optional<Price> BrokerAdapter::reference_price() const {
    if (last_fill_price_) return last_fill_price_;
    if (quote_) return quote_->bid + (quote_->ask - quote_->bid) / 2;
    return std::nullopt;
}

RiskEngine::Snapshot BrokerAdapter::snapshot() const {
    RiskEngine::Snapshot s;
    s.position = positions_.position(config_.account);
    for (const auto& [id, order] : orders_) {
        Quantity& open = order.side == Side::Buy ? s.open_buy : s.open_sell;
        open = saturating_add(open, reserved(order));
    }
    s.reference = reference_price();
    if (quote_) {
        s.best_bid = quote_->bid;
        s.best_ask = quote_->ask;
    }
    return s;
}

Quantity BrokerAdapter::reserved(const TrackedOrder& order) const {
    switch (order.state) {
        case OrderState::AwaitingOriginal: {
            // What it will be sent for if the original is canceled now.
            const TrackedOrder& original = orders_.at(*order.replaces);
            const Quantity filled = saturating_add(original.prior_filled, original.booked);
            return order.quantity > filled ? order.quantity - filled : 0;
        }
        case OrderState::Unknown:
        case OrderState::Working:
            if (!order.broker_terminal) return order.quantity > order.booked ? order.quantity - order.booked : 0;
            // Terminal: only fills the broker reported but we haven't booked.
            return order.broker_filled > order.booked ? order.broker_filled - order.booked : 0;
        case OrderState::Done:
        case OrderState::Rejected:
        case OrderState::NotSent:
            return 0;
    }
    return 0;
}

bool BrokerAdapter::live(const TrackedOrder& order) const {
    return order.state == OrderState::Unknown || order.state == OrderState::Working;
}

bool BrokerAdapter::any_unknown() const {
    for (const auto& [id, order] : orders_) {
        if (order.state == OrderState::Unknown) return true;
    }
    return false;
}

void BrokerAdapter::send(TrackedOrder& order, SubmitOutcome* outcome) {
    if (halted_ || !started_) { // the last check before anything goes out
        order.state = OrderState::NotSent;
        if (outcome) outcome->refusal = halted_ ? Refusal::Halted : Refusal::NotStarted;
        return;
    }
    const OrderIntent intent{order.client_order_id, config_.symbol, order.side,
                             order.limit_price,     order.quantity, order.time_in_force};
    // Unknown until the broker answers: if the process dies here, the
    // journal shows the request without an answer and the order is
    // reserved until a lookup settles it.
    order.state = OrderState::Unknown;
    order.sent_at = last_timestamp_.value_or(0);
    const SubmitResponse r = call_submit(intent);
    SubmitOutcome local;
    switch (r.outcome) {
        case Outcome::Ok:
            if (r.broker_order_id.empty()) {
                local.status = SubmitOutcome::Status::Ambiguous; // an answer we can't use
                break;
            }
            order.broker_order_id = r.broker_order_id;
            by_broker_id_[r.broker_order_id] = order.id;
            order.state = OrderState::Working;
            local.status = SubmitOutcome::Status::Sent;
            break;
        case Outcome::Rejected:
            order.state = OrderState::Rejected;
            local.status = SubmitOutcome::Status::BrokerRejected;
            local.broker_message = r.message;
            break;
        case Outcome::Ambiguous:
            local.status = SubmitOutcome::Status::Ambiguous;
            break;
    }
    if (outcome) *outcome = local;
}

bool BrokerAdapter::apply_report(TrackedOrder& order, const OrderReport& report) {
    // The report must be this order: same client id, symbol, side and
    // size, and the same broker id once that is known. Anything else is
    // not settled by it, and engages the kill switch.
    if (report.client_order_id != order.client_order_id || report.symbol != config_.symbol ||
        report.side != order.side || report.quantity != order.quantity || report.broker_order_id.empty() ||
        report.filled_quantity > report.quantity ||
        (report.status == BrokerOrderStatus::Filled && report.filled_quantity != report.quantity) ||
        (!order.broker_order_id.empty() && report.broker_order_id != order.broker_order_id)) {
        ++mismatched_reports_;
        engage_kill_switch_internal();
        return false;
    }
    if (order.broker_order_id.empty()) {
        order.broker_order_id = report.broker_order_id;
        by_broker_id_[report.broker_order_id] = order.id;
    }
    if (order.state == OrderState::Unknown) order.state = OrderState::Working;
    order.broker_filled = std::max(order.broker_filled, report.filled_quantity);
    if (!order.broker_terminal) order.broker_status = report.status;
    if (is_terminal(report.status)) order.broker_terminal = true; // never un-terminates
    return true;
}

void BrokerAdapter::settle_unknown() {
    // Lookup only: nothing is ever sent to settle a submit. Not found
    // proves nothing (the broker may still be accepting it, or never got
    // it), so the order stays Unknown and reserved until a lookup finds it
    // or the operator releases it with release_unknown().
    for (auto& [id, order] : orders_) {
        if (order.state != OrderState::Unknown) continue;
        const LookupResponse r = call_lookup(order.client_order_id);
        if (r.outcome == Outcome::Ok && r.report) apply_report(order, *r.report);
    }
}

bool BrokerAdapter::read_fills() {
    for (;;) {
        const std::string before = fill_cursor_;
        const FillPage page = call_fills(fill_cursor_);
        if (page.outcome != Outcome::Ok) {
            fills_behind_ = true;
            return false;
        }
        for (const Fill& fill : page.fills) {
            // Seen before (booked, or held after a halt), or another symbol:
            // nothing to book, but the cursor moves past it.
            if (booked_fill_ids_.count(fill.activity_id) != 0 || fill.symbol != config_.symbol) {
                fill_cursor_ = fill.activity_id;
                continue;
            }
            // A fill that might belong to an unsettled submit waits, with
            // the cursor, until that submit is settled; nothing new takes
            // risk until it has been read.
            if (fill.problem.empty() && by_broker_id_.count(fill.broker_order_id) == 0 && any_unknown()) {
                fills_behind_ = true;
                return false;
            }
            book(fill);
            fill_cursor_ = fill.activity_id;
        }
        if (!page.more || page.fills.empty()) {
            fills_behind_ = false;
            return true;
        }
        if (fill_cursor_ == before) { // a full page that doesn't move the cursor: the feed is stuck
            fills_behind_ = true;
            return false;
        }
    }
}

void BrokerAdapter::book(const Fill& fill) {
    booked_fill_ids_.insert(fill.activity_id);
    if (halted_ || !fill.problem.empty() || fill.price <= 0 || fill.price > config_.max_abs_price) {
        halted_ = true;
        unbooked_fills_.push_back(fill);
        return;
    }
    try {
        positions_.apply_fill(config_.account, fill.side, fill.price, fill.quantity);
    } catch (const std::overflow_error&) {
        halted_ = true;
        unbooked_fills_.push_back(fill);
        return;
    }
    ++fills_applied_;
    last_fill_price_ = fill.price;

    // An order's counters move only for a fill on its side: a fill on the
    // other side must not shrink what it still has reserved.
    auto it = by_broker_id_.find(fill.broker_order_id);
    bool explained = false;
    // Nor does an overfill: the order keeps its reservation until the
    // discrepancy is looked into.
    if (it != by_broker_id_.end() && fill.side == orders_.at(it->second).side) {
        TrackedOrder& order = orders_.at(it->second);
        explained = fill.quantity <= order.quantity - std::min(order.booked, order.quantity);
        if (explained) {
            order.booked = saturating_add(order.booked, fill.quantity);
            order.broker_filled = std::max(order.broker_filled, order.booked);
        }
    }
    if (!explained) {
        unexplained_fills_.push_back(fill);
        engage_kill_switch_internal();
    }
    check_loss_limit();
}

bool BrokerAdapter::refresh_statuses() {
    bool complete = true;
    for (auto& [id, order] : orders_) {
        if (order.state != OrderState::Working || order.broker_terminal) continue;
        const LookupResponse r = call_lookup(order.client_order_id);
        if (r.outcome != Outcome::Ok || !r.report) {
            complete = false;
            continue;
        }
        if (!apply_report(order, *r.report)) {
            complete = false;
            continue;
        }
        // A cancel the broker answered but that hasn't taken: still live and
        // not pending cancel, so ask again.
        if (order.cancel_wanted && order.cancel_sent && !order.broker_terminal &&
            r.report->status != BrokerOrderStatus::PendingCancel) {
            order.cancel_sent = false;
        }
    }
    return complete;
}

void BrokerAdapter::send_cancels() {
    if (!started_ || lookup_only_) return; // after a restore, nothing goes out until reconcile() has verified
    for (auto& [id, order] : orders_) {
        if (order.state != OrderState::Working || order.broker_terminal || !order.cancel_wanted ||
            order.cancel_sent || order.broker_order_id.empty()) {
            continue;
        }
        const CancelResponse r = call_cancel(order.broker_order_id);
        // Rejected means the broker can't cancel it (usually: already
        // done); the next status refresh says how it ended.
        if (r.outcome != Outcome::Ambiguous) order.cancel_sent = true;
    }
}

void BrokerAdapter::finish_orders() {
    for (auto& [id, order] : orders_) {
        if (order.state == OrderState::Working && order.broker_terminal && order.booked >= order.broker_filled) {
            order.state = OrderState::Done;
        }
    }
    if (!started_) return;
    for (auto& [id, order] : orders_) {
        if (order.state != OrderState::AwaitingOriginal) continue;
        if (any_unknown() || fills_behind_) return; // one unsettled submit at a time, and the feed read
        const TrackedOrder& original = orders_.at(*order.replaces);
        if (original.state != OrderState::Done && original.state != OrderState::Rejected) continue;
        // Only a confirmed cancel lets the replacement go: if the original
        // filled or expired instead, the replace didn't happen.
        const bool canceled =
            original.state == OrderState::Done && original.broker_status == BrokerOrderStatus::Canceled;
        const Quantity filled = saturating_add(original.prior_filled, original.booked);
        if (!canceled || halted_ || risk_.kill_switch_engaged(config_.account) || order.quantity <= filled) {
            order.state = OrderState::NotSent;
            continue;
        }
        order.prior_filled = filled;
        order.quantity -= filled;
        send(order, nullptr);
    }
}

void BrokerAdapter::check_loss_limit() {
    if (!last_fill_price_ || halted_ || risk_.kill_switch_engaged(config_.account)) return;
    std::int64_t pnl = 0;
    try {
        pnl = positions_.total_pnl(config_.account, *last_fill_price_);
    } catch (const std::overflow_error&) {
        halted_ = true;
        return;
    }
    if (pnl <= -config_.limits.max_loss) engage_kill_switch_internal();
}

void BrokerAdapter::engage_kill_switch_internal() {
    risk_.engage_kill_switch(config_.account);
    for (auto& [id, order] : orders_) {
        if (order.state == OrderState::AwaitingOriginal) {
            order.state = OrderState::NotSent;
        } else if (live(order) && !order.broker_terminal) {
            order.cancel_wanted = true;
        }
    }
    send_cancels();
}

bool BrokerAdapter::sync() {
    settle_unknown();
    const bool fills_read = read_fills();
    const bool statuses_read = refresh_statuses();
    send_cancels();
    finish_orders();
    return fills_read && statuses_read && !any_unknown();
}

// ---------------------------------------------------------------- gateway

// Each call is journalled before it goes out and its answer after, so a
// crash in between leaves a call without an answer: replay treats it as
// Ambiguous, which is what it was.

void BrokerAdapter::record(nlohmann::json entry) {
    if (!journal_) return;
    try {
        journal_->append(std::move(entry));
    } catch (const JournalError&) {
        halted_ = true; // nothing more goes out that the journal can't show
        throw;
    }
}

SubmitResponse BrokerAdapter::call_submit(const OrderIntent& intent) {
    nlohmann::json call = journal_detail::call("submit");
    call["intent"] = to_json(intent);
    record(std::move(call));
    SubmitResponse r = gateway_.submit(intent);
    record(journal_detail::result("submit", to_json(r)));
    return r;
}

CancelResponse BrokerAdapter::call_cancel(const std::string& id) {
    nlohmann::json call = journal_detail::call("cancel");
    call["broker_order_id"] = id;
    record(std::move(call));
    CancelResponse r = gateway_.cancel(id);
    record(journal_detail::result("cancel", to_json(r)));
    return r;
}

LookupResponse BrokerAdapter::call_lookup(const std::string& id) {
    nlohmann::json call = journal_detail::call("lookup");
    call["client_order_id"] = id;
    record(std::move(call));
    LookupResponse r = gateway_.lookup(id);
    record(journal_detail::result("lookup", to_json(r)));
    return r;
}

FillPage BrokerAdapter::call_fills(const std::string& after) {
    nlohmann::json call = journal_detail::call("fills_after");
    call["after"] = after;
    record(std::move(call));
    FillPage r = gateway_.fills_after(after);
    record(journal_detail::result("fills_after", to_json(r)));
    return r;
}

Baseline BrokerAdapter::call_baseline() {
    nlohmann::json call = journal_detail::call("baseline");
    call["symbol"] = config_.symbol;
    record(std::move(call));
    Baseline r = gateway_.baseline(config_.symbol);
    record(journal_detail::result("baseline", to_json(r)));
    return r;
}

} // namespace fulcrum::broker

#include "fulcrum/broker/journal.hpp"

#include "fulcrum/broker/broker_adapter.hpp"

#include <string>

namespace fulcrum::broker {

namespace {

using json = nlohmann::json;

const char* side_name(Side side) { return side == Side::Buy ? "buy" : "sell"; }

Side side_from(const json& j) {
    const std::string s = j.get<std::string>();
    if (s == "buy") return Side::Buy;
    if (s == "sell") return Side::Sell;
    throw std::invalid_argument("journal: bad side '" + s + "'");
}

const char* tif_name(TimeInForce tif) {
    switch (tif) {
        case TimeInForce::GTC: return "gtc";
        case TimeInForce::IOC: return "ioc";
        case TimeInForce::FOK: return "fok";
    }
    return "gtc";
}

TimeInForce tif_from(const json& j) {
    const std::string s = j.get<std::string>();
    if (s == "gtc") return TimeInForce::GTC;
    if (s == "ioc") return TimeInForce::IOC;
    if (s == "fok") return TimeInForce::FOK;
    throw std::invalid_argument("journal: bad time in force '" + s + "'");
}

Outcome outcome_from(const json& j) {
    const std::string s = j.get<std::string>();
    if (s == "ok") return Outcome::Ok;
    if (s == "rejected") return Outcome::Rejected;
    if (s == "ambiguous") return Outcome::Ambiguous;
    throw std::invalid_argument("journal: bad outcome '" + s + "'");
}

BrokerOrderStatus status_from(const json& j) {
    const std::string s = j.get<std::string>();
    for (auto st : {BrokerOrderStatus::New, BrokerOrderStatus::PartiallyFilled, BrokerOrderStatus::PendingCancel,
                    BrokerOrderStatus::Filled, BrokerOrderStatus::Canceled, BrokerOrderStatus::Expired,
                    BrokerOrderStatus::Rejected, BrokerOrderStatus::Other}) {
        if (s == to_string(st)) return st;
    }
    throw std::invalid_argument("journal: bad status '" + s + "'");
}

json report_json(const OrderReport& r) {
    return {{"broker_order_id", r.broker_order_id}, {"client_order_id", r.client_order_id},
            {"symbol", r.symbol},                   {"side", side_name(r.side)},
            {"qty", r.quantity},                    {"filled_qty", r.filled_quantity},
            {"status", to_string(r.status)}};
}

OrderReport report_from(const json& j) {
    return OrderReport{j.at("broker_order_id").get<std::string>(), j.at("client_order_id").get<std::string>(),
                       j.at("symbol").get<std::string>(),          side_from(j.at("side")),
                       j.at("qty").get<Quantity>(),                j.at("filled_qty").get<Quantity>(),
                       status_from(j.at("status"))};
}

json reports_json(const std::vector<OrderReport>& reports) {
    json out = json::array();
    for (const OrderReport& r : reports) out.push_back(report_json(r));
    return out;
}

// A gateway answer that can't be read back is a corrupt journal.
template <class F>
auto parse_result(const json& j, F f) {
    try {
        return f(j);
    } catch (const json::exception& e) {
        throw ReplayMismatch(std::string("journal: unreadable result: ") + e.what());
    } catch (const std::invalid_argument& e) {
        throw ReplayMismatch(e.what());
    }
}

} // namespace

// Bumped whenever replaying the same inputs would make different calls:
// a journal of another version is refused rather than misread.
// 2: an Unknown order is never released by a lookup miss.
// 3: after release_unknown() the fill feed is read before the next order.
constexpr int kJournalVersion = 3;

json to_json(const AdapterConfig& c) {
    const RiskLimits& l = c.limits;
    return {{"version", kJournalVersion},
            {"account", c.account},
            {"symbol", c.symbol},
            {"max_abs_price", c.max_abs_price},
            {"client_id_prefix", c.client_id_prefix},
            {"unknown_grace", c.unknown_grace},
            {"limits",
             {{"max_order_quantity", l.max_order_quantity},
              {"max_order_notional", l.max_order_notional},
              {"max_long", l.max_long},
              {"max_short", l.max_short},
              {"price_band_ticks", l.price_band_ticks},
              {"max_orders_per_window", l.max_orders_per_window},
              {"rate_window", l.rate_window},
              {"max_loss", l.max_loss}}}};
}

json to_json(const OrderIntent& i) {
    return {{"client_order_id", i.client_order_id}, {"symbol", i.symbol},  {"side", side_name(i.side)},
            {"limit_price", i.limit_price},         {"qty", i.quantity}, {"tif", tif_name(i.time_in_force)}};
}

json to_json(const SubmitResponse& r) {
    return {{"outcome", to_string(r.outcome)}, {"broker_order_id", r.broker_order_id}, {"message", r.message}};
}

json to_json(const CancelResponse& r) { return {{"outcome", to_string(r.outcome)}, {"message", r.message}}; }

json to_json(const LookupResponse& r) {
    json j = {{"outcome", to_string(r.outcome)}};
    j["report"] = r.report ? report_json(*r.report) : json(nullptr);
    return j;
}

json to_json(const FillPage& p) {
    json fills = json::array();
    for (const Fill& f : p.fills) {
        fills.push_back({{"id", f.activity_id},
                         {"order_id", f.broker_order_id},
                         {"symbol", f.symbol},
                         {"side", side_name(f.side)},
                         {"price", f.price},
                         {"qty", f.quantity},
                         {"problem", f.problem}});
    }
    return {{"outcome", to_string(p.outcome)}, {"fills", fills}, {"more", p.more}};
}

json to_json(const Baseline& b) {
    return {{"outcome", to_string(b.outcome)},
            {"position", b.position},
            {"open_orders", reports_json(b.open_orders)},
            {"last_fill_id", b.last_fill_id}};
}

SubmitResponse submit_response_from(const json& j) {
    return parse_result(j, [](const json& x) {
        return SubmitResponse{outcome_from(x.at("outcome")), x.at("broker_order_id").get<std::string>(),
                              x.at("message").get<std::string>()};
    });
}

CancelResponse cancel_response_from(const json& j) {
    return parse_result(j, [](const json& x) {
        return CancelResponse{outcome_from(x.at("outcome")), x.at("message").get<std::string>()};
    });
}

LookupResponse lookup_response_from(const json& j) {
    return parse_result(j, [](const json& x) {
        LookupResponse r{outcome_from(x.at("outcome")), std::nullopt};
        if (!x.at("report").is_null()) r.report = report_from(x.at("report"));
        return r;
    });
}

FillPage fill_page_from(const json& j) {
    return parse_result(j, [](const json& x) {
        FillPage p{outcome_from(x.at("outcome")), {}, x.at("more").get<bool>()};
        for (const json& f : x.at("fills")) {
            p.fills.push_back(Fill{f.at("id").get<std::string>(), f.at("order_id").get<std::string>(),
                                   f.at("symbol").get<std::string>(), side_from(f.at("side")),
                                   f.at("price").get<Price>(), f.at("qty").get<Quantity>(),
                                   f.at("problem").get<std::string>()});
        }
        return p;
    });
}

Baseline baseline_from(const json& j) {
    return parse_result(j, [](const json& x) {
        Baseline b{outcome_from(x.at("outcome")), x.at("position").get<std::int64_t>(), {},
                   x.at("last_fill_id").get<std::string>()};
        for (const json& o : x.at("open_orders")) b.open_orders.push_back(report_from(o));
        return b;
    });
}

// ---------------------------------------------------------------- Journal

void Journal::append(json entry) {
    if (failed_) throw JournalError("journal: an earlier write failed");
    json line = {{"seq", static_cast<std::uint64_t>(entries_.size())}};
    for (auto& [key, value] : entry.items()) line[key] = value;
    if (sink_) {
        *sink_ << line.dump() << '\n';
        sink_->flush();
        if (!*sink_) {
            failed_ = true;
            throw JournalError("journal: write failed");
        }
    }
    entries_.push_back(std::move(line));
}

std::vector<json> Journal::load(std::istream& in, bool* torn_tail) {
    if (torn_tail) *torn_tail = false;
    std::vector<json> entries;
    std::string line;
    while (std::getline(in, line)) {
        // getline stops at end of input without a newline only on the last
        // line: one the crash cut off part-way through writing.
        const bool unterminated = in.eof();
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        json j;
        try {
            j = json::parse(line);
        } catch (const json::exception& e) {
            if (unterminated) { // a torn last write: keep everything before it
                if (torn_tail) *torn_tail = true;
                break;
            }
            throw std::invalid_argument("journal: line " + std::to_string(entries.size() + 1) + ": " + e.what());
        }
        if (!j.is_object() || !j.contains("seq") || !j.at("seq").is_number_unsigned() ||
            j.at("seq").get<std::uint64_t>() != entries.size()) {
            throw std::invalid_argument("journal: line " + std::to_string(entries.size() + 1) +
                                        ": sequence number out of order");
        }
        entries.push_back(std::move(j));
    }
    return entries;
}

// ---------------------------------------------------------------- replay

ReplayGateway::ReplayGateway(const std::vector<json>& entries, BrokerGateway* live) : live_(live) {
    if (!live_) is_live_ = false;
    for (const json& e : entries) {
        const std::string kind = e.at("kind").get<std::string>();
        if (kind == "call") {
            json call = e;
            call.erase("seq");
            calls_.push_back(Recorded{std::move(call), std::nullopt});
        } else if (kind == "result") {
            if (calls_.empty() || calls_.back().result) {
                throw std::invalid_argument("journal: result without a call at seq " + e.at("seq").dump());
            }
            json result = e;
            result.erase("seq");
            calls_.back().result = std::move(result);
        }
    }
}

std::optional<json> ReplayGateway::take(const json& call) {
    const Recorded& r = calls_.at(next_);
    if (r.call != call) {
        throw ReplayMismatch("journal replay diverged at call " + std::to_string(next_) + ": recorded " +
                             r.call.dump() + ", replayed " + call.dump());
    }
    ++next_;
    return r.result;
}

namespace {

json call_entry(const char* op) { return {{"kind", "call"}, {"op", op}}; }

} // namespace

SubmitResponse ReplayGateway::submit(const OrderIntent& intent) {
    if (exhausted()) {
        if (live_ && is_live_) return live_->submit(intent);
        return {}; // replaying a call the crash cut off: it never left, answer Ambiguous
    }
    json call = call_entry("submit");
    call["intent"] = to_json(intent);
    auto result = take(call);
    return result ? submit_response_from(result->at("response")) : SubmitResponse{};
}

CancelResponse ReplayGateway::cancel(const std::string& id) {
    if (exhausted()) {
        if (live_ && is_live_) return live_->cancel(id);
        return {}; // replaying a call the crash cut off: it never left, answer Ambiguous
    }
    json call = call_entry("cancel");
    call["broker_order_id"] = id;
    auto result = take(call);
    return result ? cancel_response_from(result->at("response")) : CancelResponse{};
}

LookupResponse ReplayGateway::lookup(const std::string& id) {
    if (exhausted()) {
        if (live_ && is_live_) return live_->lookup(id);
        return {}; // replaying a call the crash cut off: it never left, answer Ambiguous
    }
    json call = call_entry("lookup");
    call["client_order_id"] = id;
    auto result = take(call);
    return result ? lookup_response_from(result->at("response")) : LookupResponse{};
}

FillPage ReplayGateway::fills_after(const std::string& after) {
    if (exhausted()) {
        if (live_ && is_live_) return live_->fills_after(after);
        return {}; // replaying a call the crash cut off: it never left, answer Ambiguous
    }
    json call = call_entry("fills_after");
    call["after"] = after;
    auto result = take(call);
    return result ? fill_page_from(result->at("response")) : FillPage{};
}

Baseline ReplayGateway::baseline(const std::string& symbol) {
    if (exhausted()) {
        if (live_ && is_live_) return live_->baseline(symbol);
        return {}; // replaying a call the crash cut off: it never left, answer Ambiguous
    }
    json call = call_entry("baseline");
    call["symbol"] = symbol;
    auto result = take(call);
    return result ? baseline_from(result->at("response")) : Baseline{};
}

void replay_inputs(const std::vector<json>& entries, BrokerAdapter& adapter, const ReplayGateway& gateway) {
    if (gateway.is_live()) throw ReplayMismatch("journal replay: the gateway is already live");
    bool configured = false;
    for (const json& e : entries) {
        if (e.at("kind") == "config") {
            json recorded = e.at("config");
            if (!recorded.is_object() || recorded.value("version", 0) != kJournalVersion) {
                throw ReplayMismatch("journal replay: journal version " + recorded.value("version", json(0)).dump() +
                                     " is not " + std::to_string(kJournalVersion) +
                                     "; replay it with the build that wrote it");
            }
            if (recorded != to_json(adapter.config())) {
                throw ReplayMismatch("journal replay: the journal was written with a different configuration: " +
                                     recorded.dump());
            }
            configured = true;
            continue;
        }
        if (e.at("kind") != "input") continue;
        if (!configured) throw ReplayMismatch("journal replay: an input before the configuration");
        const std::string op = e.at("op").get<std::string>();
        const Timestamp now = e.at("now").get<Timestamp>();
        if (op == "start") {
            adapter.start(now);
        } else if (op == "reconcile") {
            adapter.reconcile(now);
        } else if (op == "submit") {
            adapter.submit(e.at("id").get<OrderId>(), side_from(e.at("side")),
                           e.at("type").get<std::string>() == "market" ? OrderType::Market : OrderType::Limit,
                           e.at("price").get<Price>(), e.at("qty").get<Quantity>(), tif_from(e.at("tif")), now);
        } else if (op == "replace") {
            adapter.replace(e.at("id").get<OrderId>(), e.at("new_id").get<OrderId>(), e.at("price").get<Price>(),
                            e.at("qty").get<Quantity>(), now);
        } else if (op == "cancel") {
            adapter.cancel(e.at("id").get<OrderId>(), now);
        } else if (op == "quote") {
            adapter.update_quote(e.at("bid").get<Price>(), e.at("ask").get<Price>(), now);
        } else if (op == "poll") {
            adapter.poll(now);
        } else if (op == "kill") {
            adapter.engage_kill_switch(now);
        } else if (op == "unkill") {
            adapter.disengage_kill_switch(now);
        } else if (op == "release_unknown") {
            adapter.release_unknown(e.at("id").get<OrderId>(), now);
        } else if (op == "ack_unexplained") {
            adapter.acknowledge_unexplained_fills(e.at("count").get<std::size_t>(), now);
        } else if (op == "require_reconcile") {
            adapter.require_reconcile();
        } else {
            throw ReplayMismatch("journal: unknown input '" + op + "'");
        }
    }
    if (!gateway.exhausted()) {
        throw ReplayMismatch("journal replay ended with recorded calls it never made");
    }
}

void restore(const std::vector<json>& entries, BrokerAdapter& adapter, ReplayGateway& gateway) {
    replay_inputs(entries, adapter, gateway);
    adapter.require_reconcile();
    gateway.go_live();
}

// Used by BrokerAdapter to write its entries.
namespace journal_detail {

json input(const char* op, Timestamp now) { return {{"kind", "input"}, {"op", op}, {"now", now}}; }

json call(const char* op) { return call_entry(op); }

json result(const char* op, json response) {
    return {{"kind", "result"}, {"op", op}, {"response", std::move(response)}};
}

const char* side(Side s) { return side_name(s); }
const char* tif(TimeInForce t) { return tif_name(t); }

} // namespace journal_detail

} // namespace fulcrum::broker

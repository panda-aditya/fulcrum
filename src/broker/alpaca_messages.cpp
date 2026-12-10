#include "fulcrum/broker/alpaca_messages.hpp"

#include "fulcrum/broker/decimal.hpp"
#include "fulcrum/broker/json_exact.hpp"

#include <stdexcept>

namespace fulcrum::broker {

bool is_terminal(BrokerOrderStatus status) {
    switch (status) {
        case BrokerOrderStatus::Filled:
        case BrokerOrderStatus::Canceled:
        case BrokerOrderStatus::Expired:
        case BrokerOrderStatus::Rejected:
            return true;
        default:
            return false;
    }
}

const char* to_string(BrokerOrderStatus status) {
    switch (status) {
        case BrokerOrderStatus::New:             return "new";
        case BrokerOrderStatus::PartiallyFilled: return "partially_filled";
        case BrokerOrderStatus::PendingCancel:   return "pending_cancel";
        case BrokerOrderStatus::Filled:          return "filled";
        case BrokerOrderStatus::Canceled:        return "canceled";
        case BrokerOrderStatus::Expired:         return "expired";
        case BrokerOrderStatus::Rejected:        return "rejected";
        case BrokerOrderStatus::Other:           return "other";
    }
    return "other";
}

const char* to_string(Outcome outcome) {
    switch (outcome) {
        case Outcome::Ok:        return "ok";
        case Outcome::Rejected:  return "rejected";
        case Outcome::Ambiguous: return "ambiguous";
    }
    return "ambiguous";
}

} // namespace fulcrum::broker

namespace fulcrum::broker::alpaca {

namespace {

using json = nlohmann::json;

const std::string& text_field(const json& object, const char* key) {
    if (!object.is_object()) throw std::invalid_argument("alpaca: expected an object");
    const auto it = object.find(key);
    if (it == object.end() || !it->is_string()) {
        throw std::invalid_argument(std::string("alpaca: missing or non-text field '") + key + "'");
    }
    return it->get_ref<const std::string&>();
}

} // namespace

std::string order_request_body(const OrderIntent& intent) {
    if (!decimal::is_legal_equity_limit(intent.limit_price)) {
        throw std::invalid_argument("alpaca: illegal limit price " + decimal::format_price(intent.limit_price));
    }
    if (intent.quantity == 0) throw std::invalid_argument("alpaca: zero quantity");
    const char* tif = nullptr;
    switch (intent.time_in_force) {
        case TimeInForce::GTC: tif = "day"; break;
        case TimeInForce::IOC: tif = "ioc"; break;
        case TimeInForce::FOK: throw std::invalid_argument("alpaca: fill-or-kill is not supported");
    }
    json body = {
        {"client_order_id", intent.client_order_id},
        {"limit_price", decimal::format_price(intent.limit_price)},
        {"qty", decimal::format_quantity(intent.quantity)},
        {"side", intent.side == Side::Buy ? "buy" : "sell"},
        {"symbol", intent.symbol},
        {"time_in_force", tif},
        {"type", "limit"},
    };
    return body.dump();
}

BrokerOrderStatus parse_status(std::string_view status) {
    if (status == "new" || status == "accepted" || status == "pending_new" || status == "accepted_for_bidding") {
        return BrokerOrderStatus::New;
    }
    if (status == "partially_filled") return BrokerOrderStatus::PartiallyFilled;
    if (status == "pending_cancel") return BrokerOrderStatus::PendingCancel;
    if (status == "filled") return BrokerOrderStatus::Filled;
    if (status == "canceled") return BrokerOrderStatus::Canceled;
    if (status == "expired") return BrokerOrderStatus::Expired;
    if (status == "rejected") return BrokerOrderStatus::Rejected;
    // done_for_day, stopped, suspended, calculated, pending_replace,
    // replaced...: none is a promise that nothing more fills, so they are
    // treated as working.
    return BrokerOrderStatus::Other;
}

Side parse_side(std::string_view side) {
    if (side == "buy") return Side::Buy;
    if (side == "sell" || side == "sell_short") return Side::Sell;
    throw std::invalid_argument("alpaca: unknown side '" + std::string(side) + "'");
}

OrderReport parse_order(const json& order) {
    OrderReport r;
    r.broker_order_id = text_field(order, "id");
    r.client_order_id = text_field(order, "client_order_id");
    r.symbol = text_field(order, "symbol");
    r.side = parse_side(text_field(order, "side"));
    r.quantity = decimal::parse_quantity(text_field(order, "qty"));
    r.filled_quantity = decimal::parse_quantity(text_field(order, "filled_qty"));
    r.status = parse_status(text_field(order, "status"));
    return r;
}

std::vector<Fill> parse_fills(const json& activities) {
    if (!activities.is_array()) throw std::invalid_argument("alpaca: activities must be an array");
    std::vector<Fill> fills;
    fills.reserve(activities.size());
    for (const json& a : activities) {
        if (a.contains("activity_type") && text_field(a, "activity_type") != "FILL") {
            throw std::invalid_argument("alpaca: non-fill activity in the fill feed");
        }
        // The id and symbol must be readable: without them the activity
        // can't be placed in the feed or scoped, and the page is refused.
        Fill f;
        f.activity_id = text_field(a, "id");
        f.symbol = text_field(a, "symbol");
        // The rest may not fit what the adapter can represent (a
        // fractional share, an out-of-range price). The fill is still
        // returned, with the reason, so the adapter decides: skip it for
        // another symbol, halt on it for its own.
        // The reason is a fixed code naming the field, never the field's
        // text: it is journalled, and broker text can carry anything.
        const char* field = "order_id";
        try {
            f.broker_order_id = text_field(a, "order_id");
            field = "side";
            f.side = parse_side(text_field(a, "side"));
            field = "price";
            f.price = decimal::parse_price(text_field(a, "price"));
            field = "qty";
            f.quantity = decimal::parse_quantity(text_field(a, "qty"));
            if (f.quantity == 0) throw std::invalid_argument("zero");
        } catch (const std::exception&) {
            f.broker_order_id.clear();
            f.side = Side::Buy;
            f.price = 0;
            f.quantity = 0;
            f.problem = std::string("unreadable ") + field;
        }
        fills.push_back(std::move(f));
    }
    return fills;
}

std::int64_t parse_position(const json& position) {
    const std::int64_t qty = decimal::parse_signed_quantity(text_field(position, "qty"));
    // Alpaca reports shorts as a negative qty with side "short"; accept a
    // positive qty with side "short" too.
    if (position.contains("side") && text_field(position, "side") == "short" && qty > 0) return -qty;
    return qty;
}

Quote parse_latest_quote(const json& response) {
    if (!response.is_object() || !response.contains("quote")) {
        throw std::invalid_argument("alpaca: latest quote response has no 'quote'");
    }
    const json& q = response.at("quote");
    Quote quote;
    quote.bid = decimal::parse_price(text_field(q, "bp"));
    quote.ask = decimal::parse_price(text_field(q, "ap"));
    return quote;
}

std::string error_message(std::string_view body, const std::vector<std::string>& secrets) {
    std::string message(body);
    try {
        const json j = parse_json_exact(body);
        if (j.is_object() && j.contains("message") && j.at("message").is_string()) {
            message = j.at("message").get<std::string>();
        }
    } catch (const std::invalid_argument&) {
    }
    // Secrets out first, on the whole text, so none can straddle the cut.
    for (const std::string& secret : secrets) {
        if (secret.empty()) continue;
        for (std::size_t at = message.find(secret); at != std::string::npos; at = message.find(secret, at)) {
            message.replace(at, secret.size(), "[redacted]");
        }
    }
    // Only printable ASCII, and not much of it: this text is journalled and
    // printed.
    std::string out;
    for (char c : message) {
        if (out.size() == 200) {
            out += "...";
            break;
        }
        out += (c >= 0x20 && c < 0x7f) ? c : '?';
    }
    return out;
}

} // namespace fulcrum::broker::alpaca

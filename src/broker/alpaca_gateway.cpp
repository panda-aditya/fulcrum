#include "fulcrum/broker/alpaca_gateway.hpp"

#include "fulcrum/broker/json_exact.hpp"

#include <exception>

namespace fulcrum::broker {

namespace {

bool ok_status(long status) { return status == 200 || status == 201 || status == 204; }
// A 4xx is the broker refusing the request before acting on it, except a
// 408: the request timed out on the way and may still be processed.
bool definite_refusal(long status) { return status >= 400 && status < 500 && status != 408; }

} // namespace

std::string url_encode(const std::string& text) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : text) {
        const bool unreserved = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                                c == '-' || c == '_' || c == '.' || c == '~';
        if (unreserved) {
            out += static_cast<char>(c);
        } else {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 0xF];
        }
    }
    return out;
}

AlpacaGateway::AlpacaGateway(AlpacaConfig config, HttpTransport& transport)
    : config_(std::move(config)), transport_(transport) {}

HttpRequest AlpacaGateway::request(const char* method, std::string url, std::string body) const {
    HttpRequest r;
    r.method = method;
    r.url = std::move(url);
    r.headers = {{"APCA-API-KEY-ID", config_.key_id},
                 {"APCA-API-SECRET-KEY", config_.secret_key},
                 {"Accept", "application/json"}};
    if (!body.empty()) r.headers.emplace_back("Content-Type", "application/json");
    r.body = std::move(body);
    return r;
}

std::string AlpacaGateway::safe_message(const std::string& body) const {
    return alpaca::error_message(body, {config_.secret_key, config_.key_id});
}

std::optional<HttpResponse> AlpacaGateway::send(const HttpRequest& request) {
    try {
        return transport_.send(request);
    } catch (const std::exception&) {
        return std::nullopt; // TransportError, or anything else: no usable answer
    }
}

SubmitResponse AlpacaGateway::submit(const OrderIntent& intent) {
    std::string body;
    try {
        body = alpaca::order_request_body(intent);
    } catch (const std::exception& e) {
        return SubmitResponse{Outcome::Rejected, "", e.what()}; // never sent
    }
    const auto response = send(request("POST", config_.trading_url + "/v2/orders", std::move(body)));
    if (!response) return SubmitResponse{Outcome::Ambiguous, "", ""};
    if (ok_status(response->status)) {
        try {
            const OrderReport order = alpaca::parse_order(parse_json_exact(response->body));
            if (order.client_order_id == intent.client_order_id && !order.broker_order_id.empty() &&
                order.symbol == intent.symbol && order.side == intent.side && order.quantity == intent.quantity &&
                order.filled_quantity <= order.quantity &&
                (order.status != BrokerOrderStatus::Filled || order.filled_quantity == order.quantity)) {
                return SubmitResponse{Outcome::Ok, order.broker_order_id, ""};
            }
        } catch (const std::exception&) {
        }
        return SubmitResponse{Outcome::Ambiguous, "", ""}; // accepted, but we can't read what
    }
    if (definite_refusal(response->status)) {
        std::string message = safe_message(response->body);
        // A duplicate client_order_id means an order with this id exists.
        if (message.find("client_order_id") != std::string::npos) return SubmitResponse{Outcome::Ambiguous, "", ""};
        return SubmitResponse{Outcome::Rejected, "", std::move(message)};
    }
    return SubmitResponse{Outcome::Ambiguous, "", ""};
}

CancelResponse AlpacaGateway::cancel(const std::string& broker_order_id) {
    const auto response =
        send(request("DELETE", config_.trading_url + "/v2/orders/" + url_encode(broker_order_id)));
    if (!response) return CancelResponse{Outcome::Ambiguous, ""};
    if (ok_status(response->status)) return CancelResponse{Outcome::Ok, ""};
    if (response->status == 404 || response->status == 422) {
        return CancelResponse{Outcome::Rejected, safe_message(response->body)};
    }
    return CancelResponse{Outcome::Ambiguous, ""};
}

LookupResponse AlpacaGateway::lookup(const std::string& client_order_id) {
    const auto response = send(request("GET", config_.trading_url + "/v2/orders:by_client_order_id?client_order_id=" +
                                                  url_encode(client_order_id)));
    if (!response) return LookupResponse{Outcome::Ambiguous, std::nullopt};
    if (response->status == 404) return LookupResponse{Outcome::Rejected, std::nullopt};
    if (!ok_status(response->status)) return LookupResponse{Outcome::Ambiguous, std::nullopt};
    try {
        OrderReport report = alpaca::parse_order(parse_json_exact(response->body));
        if (report.client_order_id != client_order_id) return LookupResponse{Outcome::Ambiguous, std::nullopt};
        return LookupResponse{Outcome::Ok, std::move(report)};
    } catch (const std::exception&) {
        return LookupResponse{Outcome::Ambiguous, std::nullopt};
    }
}

FillPage AlpacaGateway::fills_after(const std::string& after) {
    std::string url = config_.trading_url + "/v2/account/activities/FILL?direction=asc&page_size=" +
                      std::to_string(config_.fill_page_size);
    if (!after.empty()) url += "&page_token=" + url_encode(after);
    const auto response = send(request("GET", std::move(url)));
    if (!response || !ok_status(response->status)) return FillPage{Outcome::Ambiguous, {}, false};
    try {
        FillPage page{Outcome::Ok, alpaca::parse_fills(parse_json_exact(response->body)), false};
        page.more = page.fills.size() == config_.fill_page_size;
        return page;
    } catch (const std::exception&) {
        return FillPage{Outcome::Ambiguous, {}, false};
    }
}

std::optional<std::string> AlpacaGateway::newest_fill_id() {
    const auto response =
        send(request("GET", config_.trading_url + "/v2/account/activities/FILL?direction=desc&page_size=1"));
    if (!response || !ok_status(response->status)) return std::nullopt;
    try {
        const auto fills = alpaca::parse_fills(parse_json_exact(response->body));
        return fills.empty() ? std::string() : fills.front().activity_id;
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

Baseline AlpacaGateway::baseline(const std::string& symbol) {
    // Newest fill id, position, open orders, newest fill id again. If a fill
    // landed in between, the position and the cursor may disagree: try
    // again, and give up as Ambiguous if the account keeps trading.
    for (int attempt = 0; attempt < 3; ++attempt) {
        const auto before = newest_fill_id();
        if (!before) return Baseline{};
        Baseline b{Outcome::Ok, 0, {}, *before};
        try {
            const auto position =
                send(request("GET", config_.trading_url + "/v2/positions/" + url_encode(symbol)));
            if (!position) return Baseline{};
            if (position->status == 404) {
                b.position = 0; // no position
            } else if (ok_status(position->status)) {
                b.position = alpaca::parse_position(parse_json_exact(position->body));
            } else {
                return Baseline{};
            }

            const auto orders = send(request(
                "GET", config_.trading_url + "/v2/orders?status=open&limit=500&symbols=" + url_encode(symbol)));
            if (!orders || !ok_status(orders->status)) return Baseline{};
            const auto open = parse_json_exact(orders->body);
            if (!open.is_array() || open.size() >= 500) return Baseline{}; // can't be sure it's all of them
            for (const auto& o : open) {
                OrderReport report = alpaca::parse_order(o);
                if (report.symbol == symbol) b.open_orders.push_back(std::move(report));
            }
        } catch (const std::exception&) {
            return Baseline{}; // e.g. a fractional or notional order the adapter can't account for
        }
        const auto after = newest_fill_id();
        if (!after) return Baseline{};
        if (*after == *before) return b;
    }
    return Baseline{};
}

std::optional<alpaca::Quote> AlpacaGateway::latest_quote(const std::string& symbol) {
    const auto response =
        send(request("GET", config_.data_url + "/v2/stocks/" + url_encode(symbol) + "/quotes/latest"));
    if (!response || !ok_status(response->status)) return std::nullopt;
    try {
        return alpaca::parse_latest_quote(parse_json_exact(response->body));
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

} // namespace fulcrum::broker

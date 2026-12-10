#pragma once

#include "fulcrum/broker/broker_gateway.hpp"

#include <nlohmann/json.hpp>

#include <string>
#include <string_view>
#include <vector>

// Alpaca Trading API v2 and Market Data v2 messages, mapped to and from
// the gateway's plain data. Every price and quantity goes through
// decimal::, never a double: parse with parse_json_exact first.
namespace fulcrum::broker::alpaca {

// The JSON body of POST /v2/orders. Keys are sorted, so the same intent
// always gives the same bytes:
//   {"client_order_id":"...","limit_price":"123.45","qty":"10",
//    "side":"buy","symbol":"SPY","time_in_force":"day","type":"limit"}
// Throws std::invalid_argument for an intent the adapter should never
// build: an illegal price increment, zero quantity, or FOK.
std::string order_request_body(const OrderIntent& intent);

BrokerOrderStatus parse_status(std::string_view status);
Side parse_side(std::string_view side); // "buy", "sell", "sell_short"

// An order object (from POST /v2/orders, GET /v2/orders/...).
OrderReport parse_order(const nlohmann::json& order);

// The array from GET /v2/account/activities/FILL. Throws if an activity
// has no readable id or symbol; any other field that can't be read leaves
// the fill with price and quantity 0 and a fixed reason ("unreadable
// side", ...) in Fill::problem: never the field's own text.
std::vector<Fill> parse_fills(const nlohmann::json& activities);

// The signed position from GET /v2/positions/{symbol}.
std::int64_t parse_position(const nlohmann::json& position);

struct Quote {
    Price bid = 0;
    Price ask = 0;

    bool operator==(const Quote&) const = default;
};

// GET /v2/stocks/{symbol}/quotes/latest on the market data API. Its prices
// are JSON numbers, which parse_json_exact keeps as text.
Quote parse_latest_quote(const nlohmann::json& response);

// The "message" of an error body, or the body itself if it isn't JSON,
// with every occurrence of each of `secrets` replaced by "[redacted]",
// then cut to printable ASCII, at most 200 characters.
std::string error_message(std::string_view body, const std::vector<std::string>& secrets = {});

} // namespace fulcrum::broker::alpaca

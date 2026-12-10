#pragma once

#include "fulcrum/broker/alpaca_messages.hpp"
#include "fulcrum/broker/broker_gateway.hpp"
#include "fulcrum/broker/http_transport.hpp"

#include <cstddef>
#include <optional>
#include <string>

namespace fulcrum::broker {

struct AlpacaConfig {
    std::string trading_url = "https://paper-api.alpaca.markets";
    std::string data_url = "https://data.alpaca.markets";
    std::string key_id;     // from APCA_API_KEY_ID; sent as a header, never logged
    std::string secret_key; // from APCA_API_SECRET_KEY; sent as a header, never logged
    std::size_t fill_page_size = 100;
};

// BrokerGateway over Alpaca's Trading API v2.
//
// Answers are mapped conservatively: anything that may have taken effect
// is Ambiguous, never Rejected.
//   submit   200 with a matching order -> Ok; 4xx other than 408 ->
//            Rejected (the order was refused before it existed); 408, 5xx,
//            a transport failure or an unreadable 200 -> Ambiguous.
//   cancel   200/204 -> Ok; 404/422 (no such order, or not cancelable)
//            -> Rejected; 429, 5xx, transport -> Ambiguous, so it's retried.
//   lookup   200 -> Ok; 404 -> Rejected (the broker never got it);
//            anything else -> Ambiguous.
//   fills    GET /v2/account/activities/FILL, direction=asc, paged with
//            page_token = the last activity id read.
//   baseline the account's newest fill id (direction=desc, page_size=1),
//            the symbol's position (404 means flat) and open orders, then
//            the newest fill id again; retried if a fill landed in between.
// Broker error text is cut to printable ASCII and has the configured keys
// removed before it is returned. It never throws.
class AlpacaGateway : public BrokerGateway {
public:
    AlpacaGateway(AlpacaConfig config, HttpTransport& transport);

    SubmitResponse submit(const OrderIntent& intent) override;
    CancelResponse cancel(const std::string& broker_order_id) override;
    LookupResponse lookup(const std::string& client_order_id) override;
    FillPage fills_after(const std::string& after_activity_id) override;
    Baseline baseline(const std::string& symbol) override;

    // The latest quote from the market data API, or nullopt if it can't be
    // read. Not part of BrokerGateway: the caller passes it to
    // BrokerAdapter::update_quote, which journals it as an input.
    std::optional<alpaca::Quote> latest_quote(const std::string& symbol);

private:
    AlpacaConfig config_;
    HttpTransport& transport_;

    HttpRequest request(const char* method, std::string url, std::string body = {}) const;
    std::optional<HttpResponse> send(const HttpRequest& request);
    std::optional<std::string> newest_fill_id(); // nullopt if it can't be read
    // The broker's error text, with the configured keys removed.
    std::string safe_message(const std::string& body) const;
};

// Percent-encodes everything but unreserved characters (RFC 3986).
std::string url_encode(const std::string& text);

} // namespace fulcrum::broker

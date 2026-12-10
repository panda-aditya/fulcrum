#include "fulcrum/broker/alpaca_gateway.hpp"

#include <gtest/gtest.h>

#include <deque>
#include <optional>

namespace fulcrum::broker {
namespace {

// Returns scripted responses in order and records every request. An empty
// optional in the script means the response is lost (TransportError).
class ScriptedTransport : public HttpTransport {
public:
    std::deque<std::optional<HttpResponse>> script;
    std::vector<HttpRequest> requests;

    HttpResponse send(const HttpRequest& request) override {
        requests.push_back(request);
        if (script.empty()) throw TransportError("no scripted response");
        auto next = script.front();
        script.pop_front();
        if (!next) throw TransportError("connection reset");
        return *next;
    }
};

const std::string kBase = "https://paper-api.alpaca.markets";

AlpacaConfig config() {
    AlpacaConfig c;
    c.key_id = "PKTESTKEY";
    c.secret_key = "TESTSECRET";
    c.fill_page_size = 2;
    return c;
}

std::string order_json(const std::string& client_id, const std::string& status = "accepted",
                       const std::string& filled = "0") {
    return R"({"id":"oid-1","client_order_id":")" + client_id +
           R"(","symbol":"SPY","side":"buy","qty":"10","filled_qty":")" + filled + R"(","status":")" + status + R"("})";
}

const std::string* header(const HttpRequest& r, const std::string& name) {
    for (const auto& [n, v] : r.headers) {
        if (n == name) return &v;
    }
    return nullptr;
}

OrderIntent intent(Price price) { return OrderIntent{"fulcrum-1", "SPY", Side::Buy, price, 10, TimeInForce::GTC}; }

TEST(AlpacaGateway, SubmitSendsTheExactRequest) {
    ScriptedTransport t;
    AlpacaGateway g(config(), t);
    t.script.push_back(HttpResponse{200, order_json("fulcrum-1")});
    EXPECT_EQ(g.submit(intent(4'501'200)), (SubmitResponse{Outcome::Ok, "oid-1", ""}));
    ASSERT_EQ(t.requests.size(), 1u);
    const HttpRequest& r = t.requests[0];
    EXPECT_EQ(r.method, "POST");
    EXPECT_EQ(r.url, kBase + "/v2/orders");
    EXPECT_EQ(r.body, R"({"client_order_id":"fulcrum-1","limit_price":"450.12","qty":"10","side":"buy",)"
                      R"("symbol":"SPY","time_in_force":"day","type":"limit"})");
    ASSERT_NE(header(r, "APCA-API-KEY-ID"), nullptr);
    EXPECT_EQ(*header(r, "APCA-API-KEY-ID"), "PKTESTKEY");
    EXPECT_EQ(*header(r, "APCA-API-SECRET-KEY"), "TESTSECRET");
    EXPECT_EQ(*header(r, "Content-Type"), "application/json");
    EXPECT_EQ(describe(r).find("TESTSECRET"), std::string::npos);
}

TEST(AlpacaGateway, SubmitBodyAtTheDollarBoundary) {
    ScriptedTransport t;
    AlpacaGateway g(config(), t);
    t.script = {HttpResponse{200, order_json("fulcrum-1")}, HttpResponse{200, order_json("fulcrum-1")}};
    g.submit(intent(9'999));  // $0.9999
    g.submit(intent(10'000)); // $1.00
    EXPECT_NE(t.requests[0].body.find(R"("limit_price":"0.9999")"), std::string::npos);
    EXPECT_NE(t.requests[1].body.find(R"("limit_price":"1.00")"), std::string::npos);
    // $1.0001 never leaves the process.
    const SubmitResponse r = g.submit(intent(10'001));
    EXPECT_EQ(r.outcome, Outcome::Rejected);
    EXPECT_EQ(t.requests.size(), 2u);
}

TEST(AlpacaGateway, SubmitAnswersAreMappedConservatively) {
    ScriptedTransport t;
    AlpacaGateway g(config(), t);
    t.script = {
        HttpResponse{422, R"({"code":40010001,"message":"client_order_id must be unique"})"},
        HttpResponse{403, R"({"message":"insufficient buying power"})"},
        HttpResponse{500, "oops"},
        std::nullopt,                                // lost
        HttpResponse{200, "not json"},               // accepted, unreadable
        HttpResponse{200, order_json("someone-else")}, // not our order
    };
    // A duplicate client_order_id: an order with this id exists.
    EXPECT_EQ(g.submit(intent(1'000'000)).outcome, Outcome::Ambiguous);
    EXPECT_EQ(g.submit(intent(1'000'000)).outcome, Outcome::Rejected);
    EXPECT_EQ(g.submit(intent(1'000'000)).outcome, Outcome::Ambiguous);
    EXPECT_EQ(g.submit(intent(1'000'000)).outcome, Outcome::Ambiguous);
    EXPECT_EQ(g.submit(intent(1'000'000)).outcome, Outcome::Ambiguous);
    EXPECT_EQ(g.submit(intent(1'000'000)).outcome, Outcome::Ambiguous);
}

TEST(AlpacaGateway, Cancel) {
    ScriptedTransport t;
    AlpacaGateway g(config(), t);
    t.script = {HttpResponse{204, ""}, HttpResponse{422, R"({"message":"order is not cancelable"})"},
                HttpResponse{404, "{}"}, HttpResponse{429, "slow down"}, HttpResponse{503, ""}, std::nullopt};
    EXPECT_EQ(g.cancel("oid-1").outcome, Outcome::Ok);
    EXPECT_EQ(t.requests[0].method, "DELETE");
    EXPECT_EQ(t.requests[0].url, kBase + "/v2/orders/oid-1");
    EXPECT_EQ(g.cancel("oid-1"), (CancelResponse{Outcome::Rejected, "order is not cancelable"}));
    EXPECT_EQ(g.cancel("oid-1").outcome, Outcome::Rejected);
    EXPECT_EQ(g.cancel("oid-1").outcome, Outcome::Ambiguous); // rate limited: retry
    EXPECT_EQ(g.cancel("oid-1").outcome, Outcome::Ambiguous);
    EXPECT_EQ(g.cancel("oid-1").outcome, Outcome::Ambiguous);
}

TEST(AlpacaGateway, LookupByClientOrderId) {
    ScriptedTransport t;
    AlpacaGateway g(config(), t);
    t.script = {HttpResponse{200, order_json("fulcrum-1", "filled", "10")}, HttpResponse{404, "{}"},
                HttpResponse{500, ""}, HttpResponse{200, order_json("other")}};
    const LookupResponse found = g.lookup("fulcrum-1");
    ASSERT_EQ(found.outcome, Outcome::Ok);
    EXPECT_EQ(found.report->status, BrokerOrderStatus::Filled);
    EXPECT_EQ(found.report->filled_quantity, 10u);
    EXPECT_EQ(t.requests[0].url, kBase + "/v2/orders:by_client_order_id?client_order_id=fulcrum-1");
    EXPECT_EQ(g.lookup("fulcrum-1").outcome, Outcome::Rejected);
    EXPECT_EQ(g.lookup("fulcrum-1").outcome, Outcome::Ambiguous);
    EXPECT_EQ(g.lookup("fulcrum-1").outcome, Outcome::Ambiguous);
}

TEST(AlpacaGateway, FillsAreReadOldestFirstWithPageTokens) {
    ScriptedTransport t;
    AlpacaGateway g(config(), t);
    const std::string two = R"([
        {"id":"20240102093000000::a","order_id":"oid-1","symbol":"SPY","side":"buy","price":"450.1","qty":"1"},
        {"id":"20240102093000000::b","order_id":"oid-1","symbol":"SPY","side":"buy","price":"450.1","qty":"2"}])";
    t.script = {HttpResponse{200, two}, HttpResponse{200, "[]"}, HttpResponse{200, R"({"not":"an array"})"},
                HttpResponse{502, ""}};
    const FillPage first = g.fills_after("");
    EXPECT_EQ(first.outcome, Outcome::Ok);
    EXPECT_TRUE(first.more); // a full page
    EXPECT_EQ(first.fills.at(1).quantity, 2u);
    EXPECT_EQ(t.requests[0].url, kBase + "/v2/account/activities/FILL?direction=asc&page_size=2");
    const FillPage second = g.fills_after("20240102093000000::b");
    EXPECT_FALSE(second.more);
    EXPECT_EQ(t.requests[1].url,
              kBase + "/v2/account/activities/FILL?direction=asc&page_size=2&page_token=20240102093000000%3A%3Ab");
    EXPECT_EQ(g.fills_after("x").outcome, Outcome::Ambiguous);
    EXPECT_EQ(g.fills_after("x").outcome, Outcome::Ambiguous);
}

const std::string kNewest =
    R"([{"id":"20240102::z","order_id":"o","symbol":"AAPL","side":"sell","price":"1","qty":"1"}])";
const std::string kNewer =
    R"([{"id":"20240102::zz","order_id":"o","symbol":"SPY","side":"buy","price":"1","qty":"1"}])";

TEST(AlpacaGateway, BaselineIsBracketedByTheNewestFill) {
    ScriptedTransport t;
    AlpacaGateway g(config(), t);
    t.script = {HttpResponse{200, kNewest},
                HttpResponse{404, R"({"code":40410000,"message":"position does not exist"})"},
                HttpResponse{200, "[" + order_json("someone") + "]"},
                HttpResponse{200, kNewest}};
    const Baseline b = g.baseline("SPY");
    ASSERT_EQ(b.outcome, Outcome::Ok);
    EXPECT_EQ(b.position, 0);
    ASSERT_EQ(b.open_orders.size(), 1u);
    EXPECT_EQ(b.open_orders[0].client_order_id, "someone");
    EXPECT_EQ(b.last_fill_id, "20240102::z");
    const std::string newest = kBase + "/v2/account/activities/FILL?direction=desc&page_size=1";
    EXPECT_EQ(t.requests[0].url, newest);
    EXPECT_EQ(t.requests[1].url, kBase + "/v2/positions/SPY");
    EXPECT_EQ(t.requests[2].url, kBase + "/v2/orders?status=open&limit=500&symbols=SPY");
    EXPECT_EQ(t.requests[3].url, newest);

    t.script = {HttpResponse{200, "[]"}, HttpResponse{200, R"({"symbol":"SPY","qty":"-3","side":"short"})"},
                HttpResponse{200, "[]"}, HttpResponse{200, "[]"}};
    EXPECT_EQ(g.baseline("SPY"), (Baseline{Outcome::Ok, -3, {}, ""}));
    t.script = {HttpResponse{200, "[]"}, HttpResponse{200, R"({"symbol":"SPY","qty":"-3"})"}, std::nullopt};
    EXPECT_EQ(g.baseline("SPY").outcome, Outcome::Ambiguous);
}

TEST(AlpacaGateway, BaselineRetriesWhenAFillLandsDuringIt) {
    ScriptedTransport t;
    AlpacaGateway g(config(), t);
    // Flat, then an order fills between the position and the second read.
    t.script = {HttpResponse{200, kNewest}, HttpResponse{404, "{}"}, HttpResponse{200, "[]"},
                HttpResponse{200, kNewer},  // moved: try again
                HttpResponse{200, kNewer},  HttpResponse{200, R"({"symbol":"SPY","qty":"1"})"},
                HttpResponse{200, "[]"},    HttpResponse{200, kNewer}};
    EXPECT_EQ(g.baseline("SPY"), (Baseline{Outcome::Ok, 1, {}, "20240102::zz"}));

    // An account that keeps trading: give up rather than guess.
    t.requests.clear();
    t.script.clear();
    for (int i = 0; i < 3; ++i) {
        t.script.push_back(HttpResponse{200, i % 2 ? kNewer : kNewest});
        t.script.push_back(HttpResponse{404, "{}"});
        t.script.push_back(HttpResponse{200, "[]"});
        t.script.push_back(HttpResponse{200, i % 2 ? kNewest : kNewer});
    }
    EXPECT_EQ(g.baseline("SPY").outcome, Outcome::Ambiguous);
    EXPECT_EQ(t.requests.size(), 12u);
}

TEST(AlpacaGateway, BaselineRefusesOpenOrdersItCannotAccountFor) {
    ScriptedTransport t;
    AlpacaGateway g(config(), t);
    // A notional order has no qty.
    t.script = {HttpResponse{200, "[]"}, HttpResponse{404, "{}"},
                HttpResponse{200, R"([{"id":"n","client_order_id":"x","symbol":"SPY","side":"buy",)"
                                  R"("qty":null,"notional":"100","filled_qty":"0","status":"new"}])"}};
    EXPECT_EQ(g.baseline("SPY").outcome, Outcome::Ambiguous);
}

TEST(AlpacaGateway, AnUnreadableFillKeepsItsIdAndSymbol) {
    ScriptedTransport t;
    AlpacaGateway g(config(), t);
    t.script = {HttpResponse{200, R"([
        {"id":"a1","order_id":"o1","symbol":"AAPL","side":"buy","price":"190.1","qty":"0.5"},
        {"id":"a2","order_id":"o2","symbol":"SPY","side":"buy","price":"450.1","qty":"1"}])"}};
    const FillPage page = g.fills_after("");
    ASSERT_EQ(page.outcome, Outcome::Ok);
    ASSERT_EQ(page.fills.size(), 2u);
    EXPECT_EQ(page.fills[0].activity_id, "a1");
    EXPECT_EQ(page.fills[0].symbol, "AAPL");
    EXPECT_FALSE(page.fills[0].problem.empty());
    EXPECT_TRUE(page.fills[1].problem.empty());
    EXPECT_EQ(page.fills[1].quantity, 1u);
}

TEST(AlpacaGateway, ErrorTextNeverCarriesTheKeys) {
    ScriptedTransport t;
    AlpacaGateway g(config(), t);
    t.script = {HttpResponse{403, R"({"message":"key PKTESTKEY with secret TESTSECRET is not allowed"})"},
                HttpResponse{422, "proxy says: TESTSECRET\n\x01"},
                HttpResponse{404, std::string(1000, 'x')}};
    const SubmitResponse r = g.submit(intent(1'000'000));
    EXPECT_EQ(r.outcome, Outcome::Rejected);
    EXPECT_EQ(r.message, "key [redacted] with secret [redacted] is not allowed");
    const CancelResponse c = g.cancel("oid-1");
    EXPECT_EQ(c.message.find("TESTSECRET"), std::string::npos);
    EXPECT_NE(c.message.find("[redacted]"), std::string::npos);
    EXPECT_LE(g.cancel("oid-1").message.size(), 203u);
}

TEST(AlpacaGateway, ASecretAcrossTheCutIsStillRedacted) {
    ScriptedTransport t;
    AlpacaGateway g(config(), t);
    t.script = {HttpResponse{403, std::string(195, 'x') + "TESTSECRET"}};
    const SubmitResponse r = g.submit(intent(1'000'000));
    EXPECT_EQ(r.message.find("TESTS"), std::string::npos) << r.message;
    EXPECT_EQ(r.message.find("TEST"), std::string::npos) << r.message;
}

TEST(AlpacaGateway, SubmitAnswerForADifferentOrderIsAmbiguous) {
    ScriptedTransport t;
    AlpacaGateway g(config(), t);
    // Same client id, but 10 shares where the intent is for 5.
    t.script = {HttpResponse{200, order_json("fulcrum-1")}};
    OrderIntent five = intent(1'000'000);
    five.quantity = 5;
    EXPECT_EQ(g.submit(five).outcome, Outcome::Ambiguous);
}

TEST(AlpacaGateway, SubmitAnswerWithImpossibleFillsIsAmbiguous) {
    ScriptedTransport t;
    AlpacaGateway g(config(), t);
    t.script = {HttpResponse{200, order_json("fulcrum-1", "filled", "0")},
                HttpResponse{200, order_json("fulcrum-1", "partially_filled", "11")},
                HttpResponse{200, order_json("fulcrum-1", "filled", "10")}};
    EXPECT_EQ(g.submit(intent(1'000'000)).outcome, Outcome::Ambiguous);
    EXPECT_EQ(g.submit(intent(1'000'000)).outcome, Outcome::Ambiguous);
    EXPECT_EQ(g.submit(intent(1'000'000)).outcome, Outcome::Ok);
}

TEST(AlpacaGateway, A408SubmitIsAmbiguous) {
    ScriptedTransport t;
    AlpacaGateway g(config(), t);
    t.script = {HttpResponse{408, "timeout"}, HttpResponse{429, R"({"message":"rate limit"})"}};
    EXPECT_EQ(g.submit(intent(1'000'000)).outcome, Outcome::Ambiguous);
    EXPECT_EQ(g.submit(intent(1'000'000)).outcome, Outcome::Rejected); // refused before it existed
}

TEST(AlpacaGateway, LatestQuoteFromTheDataApi) {
    ScriptedTransport t;
    AlpacaGateway g(config(), t);
    t.script = {HttpResponse{200, R"({"symbol":"SPY","quote":{"ap":451.33,"bp":451.3,"as":1,"bs":2}})"},
                HttpResponse{403, ""}};
    const auto q = g.latest_quote("SPY");
    ASSERT_TRUE(q);
    EXPECT_EQ(*q, (alpaca::Quote{4'513'000, 4'513'300}));
    EXPECT_EQ(t.requests[0].url, "https://data.alpaca.markets/v2/stocks/SPY/quotes/latest");
    EXPECT_FALSE(g.latest_quote("SPY"));
}

TEST(AlpacaGateway, UrlEncode) {
    EXPECT_EQ(url_encode("fulcrum-1_a.b~c"), "fulcrum-1_a.b~c");
    EXPECT_EQ(url_encode("a b/c?d&e"), "a%20b%2Fc%3Fd%26e");
}

} // namespace
} // namespace fulcrum::broker

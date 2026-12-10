#include "fulcrum/broker/smoke_session.hpp"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <algorithm>
#include <map>
#include <nlohmann/json.hpp>

namespace fulcrum::broker {
namespace {

using json = nlohmann::json;

// Just enough of Alpaca's paper API to run the smoke session: orders rest
// until canceled, there are no fills, and a cancel takes `cancel_delay`
// status reads to show up as canceled (Alpaca cancels asynchronously).
class FakeAlpaca : public HttpTransport {
public:
    std::string quote = R"({"symbol":"SPY","quote":{"bp":450.12,"ap":450.14,"bs":1,"as":1}})";
    int open_elsewhere = 0;
    int cancel_delay = 2;
    bool reject_second_order = false;
    bool unreadable_fill_after_cancel = false; // an SPY activity the adapter can't book
    std::vector<HttpRequest> requests;

    HttpResponse send(const HttpRequest& r) override {
        requests.push_back(r);
        const std::string trading = "https://paper-api.alpaca.markets";
        const std::string data = "https://data.alpaca.markets";
        if (r.method == "GET" && r.url == data + "/v2/stocks/SPY/quotes/latest") return {200, quote};
        if (r.method == "GET" && r.url == trading + "/v2/positions/SPY") return {404, R"({"message":"no position"})"};
        if (r.method == "GET" && r.url.rfind(trading + "/v2/orders?status=open", 0) == 0) {
            json open = json::array();
            for (int i = 0; i < open_elsewhere; ++i) open.push_back({{"id", "x"}});
            for (const auto& [id, o] : orders_) {
                if (o.status == "new") open.push_back({{"id", id}});
            }
            return {200, open.dump()};
        }
        if (r.method == "GET" && r.url.rfind(trading + "/v2/account/activities/FILL", 0) == 0) {
            const bool canceled = std::any_of(orders_.begin(), orders_.end(),
                                              [](const auto& o) { return o.second.status == "canceled"; });
            const bool asc = r.url.find("direction=asc") != std::string::npos;
            if (unreadable_fill_after_cancel && canceled && asc && orders_.size() == 2 &&
                orders_.at("oid-2").status == "canceled") {
                return {200, R"([{"id":"z1","order_id":"oid-2","symbol":"SPY","side":"buy","price":"1","qty":"0.5"}])"};
            }
            return {200, "[]"};
        }
        if (r.method == "POST" && r.url == trading + "/v2/orders") {
            const json body = json::parse(r.body);
            if (reject_second_order && !orders_.empty()) return {403, R"({"message":"insufficient buying power"})"};
            const std::string id = "oid-" + std::to_string(orders_.size() + 1);
            orders_[id] = Order{body.at("client_order_id"), body.at("qty"), "new", -1};
            by_client_[body.at("client_order_id")] = id;
            return {200, order_json(id)};
        }
        const std::string lookup = trading + "/v2/orders:by_client_order_id?client_order_id=";
        if (r.method == "GET" && r.url.rfind(lookup, 0) == 0) {
            const auto it = by_client_.find(r.url.substr(lookup.size()));
            if (it == by_client_.end()) return {404, "{}"};
            Order& o = orders_.at(it->second);
            if (o.cancel_in == 0) o.status = "canceled";
            if (o.cancel_in > 0) --o.cancel_in;
            return {200, order_json(it->second)};
        }
        const std::string cancel = trading + "/v2/orders/";
        if (r.method == "DELETE" && r.url.rfind(cancel, 0) == 0) {
            auto it = orders_.find(r.url.substr(cancel.size()));
            if (it == orders_.end() || it->second.status != "new") return {422, R"({"message":"not cancelable"})"};
            it->second.status = "pending_cancel";
            it->second.cancel_in = cancel_delay;
            return {204, ""};
        }
        return {500, "unexpected request"};
    }

    std::vector<std::string> bodies() const {
        std::vector<std::string> out;
        for (const auto& r : requests) {
            if (r.method == "POST") out.push_back(r.body);
        }
        return out;
    }

private:
    struct Order {
        std::string client_order_id;
        std::string qty;
        std::string status;
        int cancel_in;
    };
    std::map<std::string, Order> orders_;
    std::map<std::string, std::string> by_client_;

    std::string order_json(const std::string& id) const {
        const Order& o = orders_.at(id);
        return json{{"id", id},
                    {"client_order_id", o.client_order_id},
                    {"symbol", "SPY"},
                    {"side", "buy"},
                    {"qty", o.qty},
                    {"filled_qty", "0"},
                    {"status", o.status}}
            .dump();
    }
};

AlpacaConfig config() {
    AlpacaConfig c;
    c.key_id = "PKTEST";
    c.secret_key = "SECRET";
    return c;
}

TEST(SmokeSession, PricesFromTheQuoteAndRunsTheWholeCycle) {
    FakeAlpaca broker;
    AlpacaGateway gateway(config(), broker);
    int waits = 0;
    SmokeOptions options;
    options.wait = [&] { ++waits; };
    const SmokeReport report = run_smoke_session(gateway, options);
    ASSERT_TRUE(report.ok) << report.failure;
    EXPECT_TRUE(report.replay_matches);

    // Bid $450.12, 5% below is $427.614, down to the cent: $427.61; the
    // replacement is a cent lower. Both are inside the band around the
    // $450.13 mid.
    EXPECT_EQ(report.limit_price, 4'276'100);
    const std::vector<std::string> bodies = broker.bodies();
    ASSERT_EQ(bodies.size(), 2u);
    EXPECT_EQ(bodies[0], R"({"client_order_id":"fulcrum-1","limit_price":"427.61","qty":"1","side":"buy",)"
                         R"("symbol":"SPY","time_in_force":"day","type":"limit"})");
    EXPECT_EQ(bodies[1], R"({"client_order_id":"fulcrum-2","limit_price":"427.60","qty":"1","side":"buy",)"
                         R"("symbol":"SPY","time_in_force":"day","type":"limit"})");

    // The quote was read before anything was sent, and the replacement
    // went out only after the original's cancel had completed.
    EXPECT_EQ(broker.requests.front().url, "https://data.alpaca.markets/v2/stocks/SPY/quotes/latest");
    std::size_t first_cancel = 0, second_post = 0, posts = 0;
    for (std::size_t i = 0; i < broker.requests.size(); ++i) {
        if (broker.requests[i].method == "DELETE" && !first_cancel) first_cancel = i;
        if (broker.requests[i].method == "POST" && ++posts == 2) second_post = i;
    }
    EXPECT_LT(first_cancel, second_post);
    EXPECT_GT(waits, 0);

    EXPECT_EQ(report.final_state.position, 0);
    EXPECT_EQ(report.final_state.open_buy, 0u);
    ASSERT_EQ(report.final_state.orders.size(), 2u);
    for (const auto& order : report.final_state.orders) {
        EXPECT_EQ(order.state, BrokerAdapter::OrderState::Done) << order.id;
    }
}

TEST(SmokeSession, SubDollarQuoteUsesFourDecimals) {
    FakeAlpaca broker;
    broker.quote = R"({"symbol":"SPY","quote":{"bp":0.5012,"ap":0.5020}})";
    AlpacaGateway gateway(config(), broker);
    const SmokeReport report = run_smoke_session(gateway, SmokeOptions{});
    ASSERT_TRUE(report.ok) << report.failure;
    // 0.5012 - 5% = 0.47614, down to the tick: 0.4761; then 0.4760.
    const auto bodies = broker.bodies();
    ASSERT_EQ(bodies.size(), 2u);
    EXPECT_NE(bodies[0].find(R"("limit_price":"0.4761")"), std::string::npos);
    EXPECT_NE(bodies[1].find(R"("limit_price":"0.4760")"), std::string::npos);
}

TEST(SmokeSession, StopsBeforeTradingWhenTheAccountIsNotFlat) {
    FakeAlpaca broker;
    broker.open_elsewhere = 1;
    AlpacaGateway gateway(config(), broker);
    const SmokeReport report = run_smoke_session(gateway, SmokeOptions{});
    EXPECT_FALSE(report.ok);
    EXPECT_NE(report.failure.find("start"), std::string::npos);
    EXPECT_TRUE(broker.bodies().empty());
}

TEST(SmokeSession, StopsWithoutAQuote) {
    FakeAlpaca broker;
    broker.quote = "garbage";
    AlpacaGateway gateway(config(), broker);
    const SmokeReport report = run_smoke_session(gateway, SmokeOptions{});
    EXPECT_FALSE(report.ok);
    EXPECT_TRUE(broker.bodies().empty());
}

TEST(SmokeSession, RejectedReplacementIsAFailure) {
    FakeAlpaca broker;
    broker.reject_second_order = true;
    AlpacaGateway gateway(config(), broker);
    const SmokeReport report = run_smoke_session(gateway, SmokeOptions{});
    EXPECT_FALSE(report.ok);
    EXPECT_EQ(report.failure, "the replacement is rejected");
}

TEST(SmokeSession, UsesTheGivenClientIdPrefix) {
    FakeAlpaca broker;
    AlpacaGateway gateway(config(), broker);
    SmokeOptions options;
    options.client_id_prefix = "fulcrum-1700000000-";
    ASSERT_TRUE(run_smoke_session(gateway, options).ok);
    EXPECT_NE(broker.bodies()[0].find(R"("client_order_id":"fulcrum-1700000000-1")"), std::string::npos);
}

TEST(SmokeSession, AnExistingJournalIsNeverOverwritten) {
    const auto path = (std::filesystem::temp_directory_path() / "fulcrum-journal-test.jsonl").string();
    std::filesystem::remove(path);
    {
        std::ofstream first;
        ASSERT_TRUE(open_new_journal(path, first));
        first << "{\"seq\":0}\n";
    }
    std::ofstream second;
    EXPECT_FALSE(open_new_journal(path, second));
    EXPECT_FALSE(second.is_open());
    {
        std::ifstream in(path);
        std::string line;
        std::getline(in, line);
        EXPECT_EQ(line, "{\"seq\":0}");
    }
    std::filesystem::remove(path);
}

TEST(SmokeSession, RunIdsDifferWithinTheSameSecond) {
    const std::string a = new_run_id(1'700'000'000'123'456'789);
    const std::string b = new_run_id(1'700'000'000'987'654'321);
    EXPECT_EQ(a.substr(0, 11), "1700000000-");
    EXPECT_EQ(a.size(), 27u); // 16 hex digits
    EXPECT_EQ(a.find_first_not_of("0123456789abcdef", 11), std::string::npos);
    EXPECT_NE(a, b);
}

TEST(SmokeSession, UnbookedFillIsAFailure) {
    FakeAlpaca broker;
    broker.unreadable_fill_after_cancel = true;
    AlpacaGateway gateway(config(), broker);
    const SmokeReport report = run_smoke_session(gateway, SmokeOptions{});
    EXPECT_FALSE(report.ok);
    EXPECT_TRUE(report.final_state.halted);
}

TEST(SmokeSession, LegalPriceAtOrBelow) {
    EXPECT_EQ(legal_price_at_or_below(4'276'140), 4'276'100);
    EXPECT_EQ(legal_price_at_or_below(10'000), 10'000);
    EXPECT_EQ(legal_price_at_or_below(10'099), 10'000);
    EXPECT_EQ(legal_price_at_or_below(9'999), 9'999);
}

} // namespace
} // namespace fulcrum::broker

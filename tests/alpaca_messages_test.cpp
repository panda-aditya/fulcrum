#include "fulcrum/broker/alpaca_messages.hpp"
#include "fulcrum/broker/http_transport.hpp"
#include "fulcrum/broker/json_exact.hpp"

#include <gtest/gtest.h>

namespace fulcrum::broker::alpaca {
namespace {

OrderIntent intent(Price price, Quantity qty = 10, TimeInForce tif = TimeInForce::GTC) {
    return OrderIntent{"fulcrum-7", "SPY", Side::Buy, price, qty, tif};
}

TEST(AlpacaMessages, OrderBodyIsExactAndSorted) {
    EXPECT_EQ(order_request_body(intent(1'234'500)),
              R"({"client_order_id":"fulcrum-7","limit_price":"123.45","qty":"10","side":"buy",)"
              R"("symbol":"SPY","time_in_force":"day","type":"limit"})");
    OrderIntent sell = intent(500, 3, TimeInForce::IOC);
    sell.side = Side::Sell;
    EXPECT_EQ(order_request_body(sell),
              R"({"client_order_id":"fulcrum-7","limit_price":"0.05","qty":"3","side":"sell",)"
              R"("symbol":"SPY","time_in_force":"ioc","type":"limit"})");
}

TEST(AlpacaMessages, OrderBodyAtTheDollarBoundary) {
    EXPECT_NE(order_request_body(intent(9'999)).find(R"("limit_price":"0.9999")"), std::string::npos);
    EXPECT_NE(order_request_body(intent(10'000)).find(R"("limit_price":"1.00")"), std::string::npos);
    EXPECT_THROW(order_request_body(intent(10'001)), std::invalid_argument); // $1.0001
    EXPECT_THROW(order_request_body(intent(0)), std::invalid_argument);
    EXPECT_THROW(order_request_body(intent(10'000, 0)), std::invalid_argument);
    EXPECT_THROW(order_request_body(intent(10'000, 1, TimeInForce::FOK)), std::invalid_argument);
}

TEST(AlpacaMessages, ParsesAnOrder) {
    const auto j = parse_json_exact(R"({
        "id": "61e69015-8549-4bfd-b9c3-01e75843f47d", "client_order_id": "fulcrum-7",
        "symbol": "SPY", "side": "buy", "qty": "10", "filled_qty": "4",
        "type": "limit", "time_in_force": "day", "limit_price": "450.12",
        "status": "partially_filled", "extended_hours": false, "legs": null })");
    EXPECT_EQ(parse_order(j), (OrderReport{"61e69015-8549-4bfd-b9c3-01e75843f47d", "fulcrum-7", "SPY", Side::Buy, 10, 4,
                                           BrokerOrderStatus::PartiallyFilled}));
}

TEST(AlpacaMessages, StatusMapping) {
    EXPECT_EQ(parse_status("accepted"), BrokerOrderStatus::New);
    EXPECT_EQ(parse_status("pending_new"), BrokerOrderStatus::New);
    EXPECT_EQ(parse_status("canceled"), BrokerOrderStatus::Canceled);
    EXPECT_EQ(parse_status("expired"), BrokerOrderStatus::Expired);
    EXPECT_EQ(parse_status("done_for_day"), BrokerOrderStatus::Other);
    EXPECT_FALSE(is_terminal(BrokerOrderStatus::Other));
    EXPECT_FALSE(is_terminal(BrokerOrderStatus::PendingCancel));
    EXPECT_TRUE(is_terminal(BrokerOrderStatus::Expired));
}

TEST(AlpacaMessages, ParsesFillsWithSubPennyPrices) {
    const auto j = parse_json_exact(R"([
        {"id":"20240102093000123::a1","activity_type":"FILL","transaction_time":"2024-01-02T14:30:00.123Z",
         "type":"partial_fill","price":"450.1234","qty":"4","side":"buy","symbol":"SPY",
         "leaves_qty":"6","order_id":"oid-1","cum_qty":"4","order_status":"partially_filled"},
        {"id":"20240102093000123::a2","activity_type":"FILL","price":"450.13","qty":"6","side":"sell_short",
         "symbol":"SPY","order_id":"oid-2"}])");
    const auto fills = parse_fills(j);
    ASSERT_EQ(fills.size(), 2u);
    EXPECT_EQ(fills[0], (Fill{"20240102093000123::a1", "oid-1", "SPY", Side::Buy, 4'501'234, 4, {}}));
    EXPECT_EQ(fills[1].side, Side::Sell);
    EXPECT_EQ(fills[1].price, 4'501'300);
}

TEST(AlpacaMessages, RejectsBadFills) {
    EXPECT_THROW(parse_fills(parse_json_exact(R"({"id":"x"})")), std::invalid_argument);
    // Readable id and symbol, unreadable rest: kept, with the reason.
    const auto bad_price = parse_fills(parse_json_exact(
        R"([{"id":"x","order_id":"o","symbol":"S","side":"buy","price":"1.00001","qty":"1"}])"));
    ASSERT_EQ(bad_price.size(), 1u);
    EXPECT_FALSE(bad_price[0].problem.empty());
    EXPECT_EQ(bad_price[0].quantity, 0u);
    const auto fractional = parse_fills(
        parse_json_exact(R"([{"id":"x","order_id":"o","symbol":"S","side":"buy","price":"1","qty":"0.5"}])"));
    EXPECT_FALSE(fractional.at(0).problem.empty());
    EXPECT_THROW(parse_fills(parse_json_exact(R"([{"order_id":"o","symbol":"S","side":"buy","price":"1","qty":"1"}])")),
                 std::invalid_argument); // no id
    // The reason never carries the field's text.
    const auto echoed = parse_fills(parse_json_exact(
        R"([{"id":"x","order_id":"o","symbol":"AAPL","side":"APCA-SECRET-123","price":"1","qty":"1"}])"));
    EXPECT_EQ(echoed.at(0).problem, "unreadable side");
    EXPECT_THROW(parse_fills(parse_json_exact(R"([{"id":"x","activity_type":"DIV","order_id":"o","symbol":"S","side":"buy","price":"1","qty":"1"}])")),
                 std::invalid_argument);
    // A JSON number where Alpaca sends text still parses exactly.
    EXPECT_EQ(parse_fills(parse_json_exact(R"([{"id":"x","order_id":"o","symbol":"S","side":"buy","price":0.1,"qty":3}])"))[0].price,
              1'000);
}

TEST(AlpacaMessages, Positions) {
    EXPECT_EQ(parse_position(parse_json_exact(R"({"symbol":"SPY","qty":"-5","side":"short"})")), -5);
    EXPECT_EQ(parse_position(parse_json_exact(R"({"symbol":"SPY","qty":"5","side":"short"})")), -5);
    EXPECT_EQ(parse_position(parse_json_exact(R"({"symbol":"SPY","qty":"12","side":"long"})")), 12);
}

TEST(AlpacaMessages, LatestQuoteKeepsNumbersExact) {
    // 0.1 + 0.2 style values: a double would not hold 451.33 exactly.
    const auto j = parse_json_exact(
        R"({"symbol":"SPY","quote":{"t":"2024-01-02T20:59:59Z","ax":"V","ap":451.33,"as":3,"bx":"V","bp":451.3,"bs":5}})");
    EXPECT_EQ(parse_latest_quote(j), (Quote{4'513'000, 4'513'300}));
    EXPECT_THROW(parse_latest_quote(parse_json_exact(R"({"symbol":"SPY"})")), std::invalid_argument);
}

TEST(AlpacaMessages, ErrorMessage) {
    EXPECT_EQ(error_message(R"({"code":40310000,"message":"insufficient buying power"})"), "insufficient buying power");
    EXPECT_EQ(error_message("Bad Gateway"), "Bad Gateway");
}

TEST(AlpacaMessages, ExactJsonRejectsGarbage) {
    EXPECT_THROW(parse_json_exact("{\"a\":"), std::invalid_argument);
    EXPECT_EQ(parse_json_exact(R"({"n":12345678901234567890123})").at("n"), "12345678901234567890123");
}

TEST(HttpTransport, DescribeRedactsHeaderValues) {
    const HttpRequest r{"POST", "https://paper-api.alpaca.markets/v2/orders",
                        {{"APCA-API-KEY-ID", "PKSECRETKEYID"}, {"APCA-API-SECRET-KEY", "verysecret"}}, "{}"};
    const std::string d = describe(r);
    EXPECT_EQ(d.find("PKSECRETKEYID"), std::string::npos);
    EXPECT_EQ(d.find("verysecret"), std::string::npos);
    EXPECT_NE(d.find("APCA-API-KEY-ID: <redacted>"), std::string::npos);
}

} // namespace
} // namespace fulcrum::broker::alpaca

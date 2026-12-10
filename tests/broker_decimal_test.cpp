#include "fulcrum/broker/decimal.hpp"

#include <gtest/gtest.h>

#include <limits>

namespace fulcrum::broker::decimal {
namespace {

TEST(BrokerDecimal, ParsePriceExact) {
    EXPECT_EQ(parse_price("123.4567"), 1'234'567);
    EXPECT_EQ(parse_price("123.45"), 1'234'500);
    EXPECT_EQ(parse_price("123"), 1'230'000);
    EXPECT_EQ(parse_price("0.0001"), 1);
    EXPECT_EQ(parse_price("185.070000"), 1'850'700); // trailing zeros past 4 decimals
    EXPECT_EQ(parse_price("-2.5"), -25'000);
    EXPECT_EQ(parse_price("0"), 0);
    EXPECT_EQ(parse_price("922337203685477.5807"), std::numeric_limits<std::int64_t>::max());
    EXPECT_EQ(parse_price("-922337203685477.5808"), std::numeric_limits<std::int64_t>::min());
}

TEST(BrokerDecimal, ParsePriceRejects) {
    for (const char* bad : {"", ".", "1.", ".5", "+1", "1e2", "1.00005", "12.3.4", " 1", "1 ", "--1", "-", "0x10"}) {
        EXPECT_THROW(parse_price(bad), std::invalid_argument) << bad;
    }
    EXPECT_THROW(parse_price("922337203685477.5808"), std::overflow_error);
    EXPECT_THROW(parse_price("-922337203685477.5809"), std::overflow_error);
    EXPECT_THROW(parse_price("99999999999999999999"), std::overflow_error);
}

TEST(BrokerDecimal, Quantities) {
    EXPECT_EQ(parse_quantity("100"), 100u);
    EXPECT_EQ(parse_quantity("100.000000000"), 100u);
    EXPECT_EQ(parse_quantity("0"), 0u);
    EXPECT_THROW(parse_quantity("1.5"), std::invalid_argument);
    EXPECT_THROW(parse_quantity("-1"), std::invalid_argument);
    EXPECT_THROW(parse_quantity("18446744073709551616"), std::overflow_error);
    EXPECT_EQ(parse_signed_quantity("-10"), -10);
    EXPECT_EQ(parse_signed_quantity("10.0"), 10);
    EXPECT_THROW(parse_signed_quantity("-0.5"), std::invalid_argument);
    EXPECT_THROW(parse_signed_quantity("9223372036854775808"), std::overflow_error);
}

TEST(BrokerDecimal, FormatPriceRoundTrips) {
    EXPECT_EQ(format_price(1'234'567), "123.4567");
    EXPECT_EQ(format_price(1'230'000), "123.00");
    EXPECT_EQ(format_price(1'234'500), "123.45");
    EXPECT_EQ(format_price(5), "0.0005");
    EXPECT_EQ(format_price(9'999), "0.9999");
    EXPECT_EQ(format_price(-25'000), "-2.50");
    EXPECT_EQ(format_price(0), "0.00");
    for (Price p : {Price{1}, Price{99}, Price{10'000}, Price{10'050}, Price{1'234'567},
                    std::numeric_limits<Price>::max(), std::numeric_limits<Price>::min(), Price{-7}}) {
        EXPECT_EQ(parse_price(format_price(p)), p) << p;
    }
}

TEST(BrokerDecimal, LegalEquityLimitAtTheDollarBoundary) {
    EXPECT_TRUE(is_legal_equity_limit(9'999));    // $0.9999
    EXPECT_TRUE(is_legal_equity_limit(1));        // $0.0001
    EXPECT_TRUE(is_legal_equity_limit(10'000));   // $1.00
    EXPECT_FALSE(is_legal_equity_limit(10'001));  // $1.0001
    EXPECT_FALSE(is_legal_equity_limit(10'050));  // $1.005
    EXPECT_TRUE(is_legal_equity_limit(10'100));   // $1.01
    EXPECT_FALSE(is_legal_equity_limit(0));
    EXPECT_FALSE(is_legal_equity_limit(-100));
}

} // namespace
} // namespace fulcrum::broker::decimal

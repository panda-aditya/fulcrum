#include "fulcrum/lobster.hpp"

#include <gtest/gtest.h>

#include <limits>
#include <sstream>
#include <string>

namespace fulcrum::lobster {
namespace {

TEST(LobsterTime, ExactNanoseconds) {
    EXPECT_EQ(parse_time("34200.004241176"), 34'200'004'241'176);
    EXPECT_EQ(parse_time("34200"), 34'200'000'000'000);
    EXPECT_EQ(parse_time("34200.1"), 34'200'100'000'000);
    EXPECT_EQ(parse_time("0.000000001"), 1);
    EXPECT_EQ(parse_time("57599.999999999"), 57'599'999'999'999);
}

// Some LOBSTER files print times with more than nine decimals.
TEST(LobsterTime, RoundsBeyondNineDecimalsToTheNearestNanosecond) {
    EXPECT_EQ(parse_time("36754.716797047004"), 36'754'716'797'047);
    EXPECT_EQ(parse_time("34397.878728270996"), 34'397'878'728'271);
    EXPECT_EQ(parse_time("35821.088778456004"), 35'821'088'778'456);
    EXPECT_EQ(parse_time("1.0000000004"), 1'000'000'000);
    EXPECT_EQ(parse_time("1.0000000005"), 1'000'000'001); // half up
    EXPECT_EQ(parse_time("0.9999999995"), 1'000'000'000); // carries into the seconds
    EXPECT_EQ(parse_time("0.999999999999999999"), 1'000'000'000);
    EXPECT_THROW(parse_time("1.0000000000000000001"), std::invalid_argument); // 19 decimals
    EXPECT_THROW(parse_time("1.00000000050x"), std::invalid_argument);
}

TEST(LobsterTime, RoundingCarryAtTheTopOfTheRangeThrows) {
    constexpr Timestamp kMax = std::numeric_limits<Timestamp>::max();
    const std::string top = std::to_string(kMax / 1'000'000'000) + "." + std::to_string(kMax % 1'000'000'000);
    EXPECT_EQ(parse_time(top), kMax);
    EXPECT_THROW(parse_time(top + "5"), std::invalid_argument);
}

TEST(LobsterTime, RejectsAnythingButDigitsDotDigits) {
    for (const char* bad : {"", ".", "1.", ".5", "-1.0", "+1.0", "1e3", "1,5", " 1.0", "1.0 ",
                            "99999999999999999999.0"}) {
        EXPECT_THROW(parse_time(bad), std::invalid_argument) << bad;
    }
}

TEST(LobsterMessage, ParsesEveryType) {
    EXPECT_EQ(parse_message("34200.017459617,1,16113575,18,5853300,1", 1),
              (Message{34'200'017'459'617, EventType::Submit, 16113575, 18, 5853300, Side::Buy}));
    EXPECT_EQ(parse_message("34200.1,2,16113575,8,5853300,1", 1).type, EventType::PartialCancel);
    EXPECT_EQ(parse_message("34200.1,3,16113575,10,5853300,1", 1).type, EventType::Delete);
    const Message exec = parse_message("34200.1,4,16084666,100,5854000,-1", 1);
    EXPECT_EQ(exec.type, EventType::VisibleExecution);
    EXPECT_EQ(exec.side, Side::Sell);
    EXPECT_EQ(parse_message("34200.1,5,0,100,5854000,-1", 1).type, EventType::HiddenExecution);
    EXPECT_EQ(parse_message("34200.1,6,0,500,5854000,1", 1).type, EventType::Cross);
    EXPECT_EQ(parse_message("34200.1,7,0,0,-1,-1", 1).price, kHaltStarted);
    EXPECT_EQ(parse_message("34200.1,7,0,0,1,-1", 1).price, kTradingResumed);
}

TEST(LobsterMessage, IgnoresTrailingCarriageReturn) {
    EXPECT_EQ(parse_message("34200.1,1,7,18,5853300,-1\r", 1).side, Side::Sell);
}

TEST(LobsterMessage, RejectsMalformedLinesWithTheLineNumber) {
    const char* bad[] = {
        "34200.1,1,7,18,5853300",         // 5 columns
        "34200.1,1,7,18,5853300,1,9",     // 7 columns
        "34200.1,8,7,18,5853300,1",       // unknown type
        "34200.1,0,7,18,5853300,1",       // unknown type
        "34200.1,1,7,18,5853300,0",       // direction 0
        "34200.1,1,0,18,5853300,1",       // submit without an order id
        "34200.1,1,7,0,5853300,1",        // zero size
        "34200.1,1,7,18,0,1",             // zero price
        "34200.1,1,7,18,-5853300,1",      // negative price
        "34200.1,1,7,-18,5853300,1",      // negative size
        "34200.1,1,7,18,5853300.5,1",     // decimal price
        "34200.1,1,7,18, 5853300,1",      // space
        "34200.1,7,0,0,2,-1",             // halt price not -1/0/1
        "x,1,7,18,5853300,1",             // bad time
    };
    for (const char* line : bad) {
        try {
            parse_message(line, 42);
            ADD_FAILURE() << "accepted: " << line;
        } catch (const ParseError& e) {
            EXPECT_EQ(e.line(), 42u) << line;
            EXPECT_EQ(std::string(e.what()).rfind("line 42: ", 0), 0u) << e.what();
        }
    }
}

TEST(LobsterBook, ParsesLevelsAndDropsPadding) {
    const BookRow row = parse_book_row(
        "5859400,200,5853300,18,5859800,200,5853000,150,9999999999,0,-9999999999,0", 3, 1);
    EXPECT_EQ(row.asks, (std::vector<Level>{{5859400, 200}, {5859800, 200}}));
    EXPECT_EQ(row.bids, (std::vector<Level>{{5853300, 18}, {5853000, 150}}));
}

TEST(LobsterBook, OneSidedAndEmptyBooks) {
    EXPECT_TRUE(parse_book_row("9999999999,0,-9999999999,0", 1, 1).asks.empty());
    const BookRow bids_only = parse_book_row("9999999999,0,100,5", 1, 1);
    EXPECT_TRUE(bids_only.asks.empty());
    EXPECT_EQ(bids_only.bids, (std::vector<Level>{{100, 5}}));
}

TEST(LobsterBook, RejectsInconsistentRows) {
    struct Case {
        const char* line;
        std::size_t levels;
    };
    const Case bad[] = {
        {"101,5,100,5,102,5,99", 2},          // 7 columns
        {"101,0,100,5", 1},                   // real price, size 0
        {"9999999999,5,100,5", 1},            // dummy price with a size
        {"9999999999,0,100,5,102,5,99,5", 2}, // real ask after an empty one
        {"102,5,100,5,101,5,99,5", 2},        // asks falling
        {"101,5,99,5,102,5,100,5", 2},        // bids rising
        {"100,5,100,5", 1},                   // locked
        {"100,5,101,5", 1},                   // crossed
        {"1,1,-9223372036854775808,1", 1},    // nonpositive bid
        {"0,1,9999999999,0", 1},              // zero ask (and a dummy bid with the ask's padding)
        {"101,5,100,5", 0},                   // zero levels
        {"101,5,100,5", 2},                   // too few columns for 2 levels
        {"101,5,100,5", static_cast<std::size_t>(-1) / 4 + 2}, // levels * 4 would wrap to 4
    };
    for (const Case& c : bad) {
        EXPECT_THROW(parse_book_row(c.line, c.levels, 3), ParseError) << c.line;
    }
}

TEST(LobsterBook, CountLevels) {
    EXPECT_EQ(count_levels("1,2,3,4,5,6,7,8", 1), 2u);
    EXPECT_THROW(count_levels("1,2,3", 1), ParseError);
}

TEST(LobsterReaders, ReadLineByLineAndCountLines) {
    std::istringstream messages("34200.1,1,7,18,5853300,1\n34200.2,3,7,18,5853300,1\n");
    MessageReader mr(messages);
    Message m;
    ASSERT_TRUE(mr.next(m));
    EXPECT_EQ(m.type, EventType::Submit);
    ASSERT_TRUE(mr.next(m));
    EXPECT_EQ(m.type, EventType::Delete);
    EXPECT_EQ(mr.line(), 2u);
    EXPECT_FALSE(mr.next(m));

    std::istringstream book("101,5,100,5\n101,5,100,7\n101,5\n");
    BookReader br(book);
    BookRow row;
    ASSERT_TRUE(br.next(row));
    EXPECT_EQ(br.levels(), 1u);
    ASSERT_TRUE(br.next(row));
    EXPECT_EQ(row.bids.front().size, 7u);
    try {
        br.next(row);
        ADD_FAILURE() << "short row accepted";
    } catch (const ParseError& e) {
        EXPECT_EQ(e.line(), 3u);
    }
}

} // namespace
} // namespace fulcrum::lobster

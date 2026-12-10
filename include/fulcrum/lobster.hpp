#pragma once

#include "fulcrum/types.hpp"

#include <cstddef>
#include <cstdint>
#include <istream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

// Readers for LOBSTER files (lobsterdata.com): Nasdaq order-level data as a
// message file, plus an orderbook file holding the top N price levels after
// each message. Everything is parsed from the text into integers; no value
// ever passes through a floating-point type.
namespace fulcrum::lobster {

enum class EventType {
    Submit = 1,           // new limit order
    PartialCancel = 2,    // part of a resting order cancelled
    Delete = 3,           // the rest of a resting order cancelled
    VisibleExecution = 4, // a resting visible order traded
    HiddenExecution = 5,  // a hidden order traded; no visible book change
    Cross = 6,            // auction cross
    Halt = 7,             // trading halt or resume; price says which
};

// Halt messages carry their meaning in the price column.
inline constexpr Price kHaltStarted = -1;
inline constexpr Price kQuotingResumed = 0;
inline constexpr Price kTradingResumed = 1;

struct Message {
    Timestamp time = 0;   // nanoseconds after midnight
    EventType type = EventType::Submit;
    OrderId order_id = 0; // 0 when the event has no order (hidden, cross, halt)
    Quantity size = 0;
    Price price = 0;      // dollars x 10000, so one tick is $0.0001
    Side side = Side::Buy; // side of the order the event refers to

    bool operator==(const Message&) const = default;
};

struct Level {
    Price price = 0;
    Quantity size = 0;

    bool operator==(const Level&) const = default;
};

// One orderbook row, each side best first. LOBSTER pads missing levels
// with dummy prices and size 0; those are dropped, so a side may have
// fewer levels than the file.
struct BookRow {
    std::vector<Level> asks;
    std::vector<Level> bids;

    bool operator==(const BookRow&) const = default;
};

// LOBSTER's padding for an empty level.
inline constexpr Price kDummyAskPrice = 9'999'999'999;
inline constexpr Price kDummyBidPrice = -9'999'999'999;

class ParseError : public std::runtime_error {
public:
    ParseError(std::size_t line, const std::string& what)
        : std::runtime_error("line " + std::to_string(line) + ": " + what), line_(line) {}
    std::size_t line() const { return line_; }

private:
    std::size_t line_;
};

// "34200.004241176" -> 34200004241176. Up to 9 decimals, no sign, no
// exponent. Throws std::invalid_argument otherwise.
Timestamp parse_time(std::string_view text);

// One message line: Time,Type,OrderID,Size,Price,Direction. A trailing
// '\r' is ignored. Throws ParseError (with `line`) for anything malformed.
Message parse_message(std::string_view text, std::size_t line);

// One orderbook line: AskPrice1,AskSize1,BidPrice1,BidSize1,... for
// `levels` levels. Throws ParseError for the wrong column count, a size-0
// level with a real price, a dummy level followed by a real one, or prices
// out of order (asks rising, bids falling, ask above bid at the top).
BookRow parse_book_row(std::string_view text, std::size_t levels, std::size_t line);

// Number of levels in an orderbook line (columns / 4). Throws ParseError
// unless the column count is a positive multiple of 4.
std::size_t count_levels(std::string_view text, std::size_t line);

// Reads a message file line by line.
class MessageReader {
public:
    explicit MessageReader(std::istream& in) : in_(in) {}
    // False at the end of the file. Blank lines are not allowed.
    bool next(Message& out);
    std::size_t line() const { return line_; } // 1-based number of the last line read

private:
    std::istream& in_;
    std::string buffer_;
    std::size_t line_ = 0;
};

// Reads an orderbook file line by line. The level count comes from the
// first line and every later line must match it.
class BookReader {
public:
    explicit BookReader(std::istream& in) : in_(in) {}
    bool next(BookRow& out);
    std::size_t line() const { return line_; }
    std::size_t levels() const { return levels_; } // 0 until the first line is read

private:
    std::istream& in_;
    std::string buffer_;
    std::size_t line_ = 0;
    std::size_t levels_ = 0;
};

} // namespace fulcrum::lobster

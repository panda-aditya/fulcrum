#include "fulcrum/lobster.hpp"

#include <charconv>
#include <limits>
#include <string>
#include <system_error>

namespace fulcrum::lobster {

namespace {

std::string_view strip_cr(std::string_view text) {
    if (!text.empty() && text.back() == '\r') text.remove_suffix(1);
    return text;
}

std::vector<std::string_view> split(std::string_view text) {
    std::vector<std::string_view> fields;
    std::size_t start = 0;
    for (;;) {
        const std::size_t comma = text.find(',', start);
        if (comma == std::string_view::npos) {
            fields.push_back(text.substr(start));
            return fields;
        }
        fields.push_back(text.substr(start, comma - start));
        start = comma + 1;
    }
}

// The whole field must be the number: no spaces, no '+', nothing after it.
template <class Int>
bool parse_int(std::string_view text, Int& out) {
    if (text.empty() || text.front() == '+') return false;
    const char* end = text.data() + text.size();
    const auto [ptr, ec] = std::from_chars(text.data(), end, out);
    return ec == std::errc{} && ptr == end;
}

template <class Int>
Int field(std::string_view text, const char* name, std::size_t line) {
    Int value{};
    if (!parse_int(text, value)) {
        throw ParseError(line, std::string("bad ") + name + " '" + std::string(text) + "'");
    }
    return value;
}

bool is_digits(std::string_view text) {
    if (text.empty()) return false;
    for (char c : text) {
        if (c < '0' || c > '9') return false;
    }
    return true;
}

} // namespace

Timestamp parse_time(std::string_view text) {
    const std::size_t dot = text.find('.');
    const std::string_view whole = text.substr(0, dot);
    const std::string_view fraction = dot == std::string_view::npos ? std::string_view{} : text.substr(dot + 1);
    // LOBSTER writes some times with more than nine decimals, a float
    // printing artifact (34397.878728270996). Those are rounded to the
    // nearest nanosecond, half up; more than 18 decimals isn't a time.
    if (!is_digits(whole) || (dot != std::string_view::npos && !is_digits(fraction)) || fraction.size() > 18) {
        throw std::invalid_argument("bad time '" + std::string(text) + "'");
    }

    constexpr Timestamp kNanosPerSecond = 1'000'000'000;
    Timestamp seconds = 0;
    if (!parse_int(whole, seconds) || seconds > std::numeric_limits<Timestamp>::max() / kNanosPerSecond) {
        throw std::invalid_argument("time out of range '" + std::string(text) + "'");
    }
    Timestamp nanos = 0;
    for (std::size_t i = 0; i < 9; ++i) {
        nanos = nanos * 10 + (i < fraction.size() ? fraction[i] - '0' : 0);
    }
    if (fraction.size() > 9 && fraction[9] >= '5') ++nanos; // may reach 1e9: a carry into the seconds
    // seconds * 1e9 fits (checked above); adding nanos might not at the
    // very top of the range.
    const Timestamp base = seconds * kNanosPerSecond;
    if (nanos > std::numeric_limits<Timestamp>::max() - base) {
        throw std::invalid_argument("time out of range '" + std::string(text) + "'");
    }
    return base + nanos;
}

Message parse_message(std::string_view text, std::size_t line) {
    const auto fields = split(strip_cr(text));
    if (fields.size() != 6) {
        throw ParseError(line, "expected 6 columns, got " + std::to_string(fields.size()));
    }

    Message m;
    try {
        m.time = parse_time(fields[0]);
    } catch (const std::invalid_argument& e) {
        throw ParseError(line, e.what());
    }

    const int type = field<int>(fields[1], "type", line);
    if (type < 1 || type > 7) throw ParseError(line, "unknown type " + std::to_string(type));
    m.type = static_cast<EventType>(type);
    m.order_id = field<OrderId>(fields[2], "order id", line);
    m.size = field<Quantity>(fields[3], "size", line);
    m.price = field<Price>(fields[4], "price", line);
    const int direction = field<int>(fields[5], "direction", line);
    if (direction != 1 && direction != -1) {
        throw ParseError(line, "direction must be 1 or -1, got " + std::to_string(direction));
    }
    m.side = direction == 1 ? Side::Buy : Side::Sell;

    switch (m.type) {
    case EventType::Submit:
    case EventType::PartialCancel:
    case EventType::Delete:
    case EventType::VisibleExecution:
        if (m.order_id == 0) throw ParseError(line, "order id must be positive");
        [[fallthrough]];
    case EventType::HiddenExecution:
        if (m.size == 0) throw ParseError(line, "size must be positive");
        [[fallthrough]];
    case EventType::Cross:
        if (m.price <= 0) throw ParseError(line, "price must be positive");
        break;
    case EventType::Halt:
        if (m.price != kHaltStarted && m.price != kQuotingResumed && m.price != kTradingResumed) {
            throw ParseError(line, "halt price must be -1, 0 or 1");
        }
        break;
    }
    return m;
}

std::size_t count_levels(std::string_view text, std::size_t line) {
    const std::size_t columns = split(strip_cr(text)).size();
    if (columns % 4 != 0 || columns == 0) {
        throw ParseError(line, "orderbook columns must be a positive multiple of 4, got " + std::to_string(columns));
    }
    return columns / 4;
}

BookRow parse_book_row(std::string_view text, std::size_t levels, std::size_t line) {
    const auto fields = split(strip_cr(text));
    // Compared by division, so a huge `levels` can't wrap levels * 4.
    if (levels == 0 || fields.size() % 4 != 0 || fields.size() / 4 != levels) {
        throw ParseError(line, "expected " + std::to_string(levels) + " levels of 4 columns, got " +
                                   std::to_string(fields.size()) + " columns");
    }

    BookRow row;
    bool asks_ended = false;
    bool bids_ended = false;
    auto take = [&](std::size_t column, Price dummy, bool& ended, std::vector<Level>& side, const char* name) {
        const Price price = field<Price>(fields[column], "price", line);
        const Quantity size = field<Quantity>(fields[column + 1], "size", line);
        if (price == dummy && size == 0) {
            ended = true;
            return;
        }
        if (size == 0) throw ParseError(line, std::string(name) + " level with a price but size 0");
        if (price == dummy) throw ParseError(line, std::string(name) + " level with a dummy price but a size");
        if (ended) throw ParseError(line, std::string(name) + " level after an empty one");
        if (price <= 0) throw ParseError(line, std::string(name) + " price must be positive");
        side.push_back(Level{price, size});
    };
    for (std::size_t level = 0; level < levels; ++level) {
        take(level * 4, kDummyAskPrice, asks_ended, row.asks, "ask");
        take(level * 4 + 2, kDummyBidPrice, bids_ended, row.bids, "bid");
    }

    for (std::size_t i = 1; i < row.asks.size(); ++i) {
        if (row.asks[i].price <= row.asks[i - 1].price) throw ParseError(line, "ask prices must rise");
    }
    for (std::size_t i = 1; i < row.bids.size(); ++i) {
        if (row.bids[i].price >= row.bids[i - 1].price) throw ParseError(line, "bid prices must fall");
    }
    if (!row.asks.empty() && !row.bids.empty() && row.asks.front().price <= row.bids.front().price) {
        throw ParseError(line, "book is locked or crossed");
    }
    return row;
}

bool MessageReader::next(Message& out) {
    if (!std::getline(in_, buffer_)) return false;
    ++line_;
    out = parse_message(buffer_, line_);
    return true;
}

bool BookReader::next(BookRow& out) {
    if (!std::getline(in_, buffer_)) return false;
    ++line_;
    if (levels_ == 0) levels_ = count_levels(buffer_, line_);
    out = parse_book_row(buffer_, levels_, line_);
    return true;
}

} // namespace fulcrum::lobster

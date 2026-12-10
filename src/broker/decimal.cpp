#include "fulcrum/broker/decimal.hpp"

#include <limits>
#include <stdexcept>

namespace fulcrum::broker::decimal {

namespace {

bool is_digits(std::string_view text) {
    if (text.empty()) return false;
    for (char c : text) {
        if (c < '0' || c > '9') return false;
    }
    return true;
}

bool all_zeros(std::string_view text) {
    for (char c : text) {
        if (c != '0') return false;
    }
    return true;
}

struct Split {
    std::string_view whole;
    std::string_view fraction; // may be empty
};

Split split_number(std::string_view text, std::string_view original) {
    const std::size_t dot = text.find('.');
    Split s{text.substr(0, dot), {}};
    if (dot != std::string_view::npos) {
        s.fraction = text.substr(dot + 1);
        if (!is_digits(s.fraction)) {
            throw std::invalid_argument("decimal: bad number '" + std::string(original) + "'");
        }
    }
    if (!is_digits(s.whole)) throw std::invalid_argument("decimal: bad number '" + std::string(original) + "'");
    return s;
}

// Accumulates base-10 digits into an unsigned value, throwing on overflow.
std::uint64_t accumulate(std::uint64_t value, std::string_view digits, std::uint64_t limit,
                         std::string_view original) {
    for (char c : digits) {
        const std::uint64_t d = static_cast<std::uint64_t>(c - '0');
        if (value > (limit - d) / 10) {
            throw std::overflow_error("decimal: out of range '" + std::string(original) + "'");
        }
        value = value * 10 + d;
    }
    return value;
}

} // namespace

Price parse_price(std::string_view text) {
    const std::string_view original = text;
    bool negative = false;
    if (!text.empty() && text.front() == '-') {
        negative = true;
        text.remove_prefix(1);
    }
    const Split s = split_number(text, original);
    std::string_view kept = s.fraction.substr(0, std::min<std::size_t>(s.fraction.size(), kPriceDecimals));
    if (s.fraction.size() > kPriceDecimals && !all_zeros(s.fraction.substr(kPriceDecimals))) {
        throw std::invalid_argument("decimal: price finer than $0.0001 '" + std::string(original) + "'");
    }

    // Magnitude limit: int64 max for positives, |int64 min| for negatives.
    const std::uint64_t limit = negative ? std::uint64_t{1} << 63
                                         : static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
    std::uint64_t value = accumulate(0, s.whole, limit, original);
    value = accumulate(value, kept, limit, original);
    for (std::size_t i = kept.size(); i < kPriceDecimals; ++i) {
        value = accumulate(value, "0", limit, original);
    }
    if (negative) {
        if (value == (std::uint64_t{1} << 63)) return std::numeric_limits<std::int64_t>::min();
        return -static_cast<std::int64_t>(value);
    }
    return static_cast<std::int64_t>(value);
}

Quantity parse_quantity(std::string_view text) {
    const Split s = split_number(text, text);
    if (!all_zeros(s.fraction)) {
        throw std::invalid_argument("decimal: fractional shares not supported '" + std::string(text) + "'");
    }
    return accumulate(0, s.whole, std::numeric_limits<Quantity>::max(), text);
}

std::int64_t parse_signed_quantity(std::string_view text) {
    const std::string_view original = text;
    bool negative = false;
    if (!text.empty() && text.front() == '-') {
        negative = true;
        text.remove_prefix(1);
    }
    const Split s = split_number(text, original);
    if (!all_zeros(s.fraction)) {
        throw std::invalid_argument("decimal: fractional shares not supported '" + std::string(original) + "'");
    }
    // Symmetric range: -int64 max .. int64 max, matching PositionKeeper.
    const std::uint64_t value =
        accumulate(0, s.whole, static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()), original);
    const auto magnitude = static_cast<std::int64_t>(value);
    return negative ? -magnitude : magnitude;
}

std::string format_price(Price ticks) {
    const bool negative = ticks < 0;
    // Work in unsigned so int64 min has a magnitude.
    const std::uint64_t magnitude =
        negative ? static_cast<std::uint64_t>(-(ticks + 1)) + 1 : static_cast<std::uint64_t>(ticks);
    const std::uint64_t whole = magnitude / kTicksPerDollar;
    const std::uint64_t fraction = magnitude % kTicksPerDollar;
    std::string out = negative ? "-" : "";
    out += std::to_string(whole);
    out += '.';
    std::string frac = std::to_string(fraction);
    frac.insert(0, kPriceDecimals - frac.size(), '0');
    if (fraction % 100 == 0) frac.resize(2);
    out += frac;
    return out;
}

std::string format_quantity(Quantity quantity) { return std::to_string(quantity); }

bool is_legal_equity_limit(Price ticks) {
    if (ticks <= 0) return false;
    if (ticks >= kTicksPerDollar) return ticks % 100 == 0;
    return true;
}

} // namespace fulcrum::broker::decimal

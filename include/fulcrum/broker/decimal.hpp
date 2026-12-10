#pragma once

#include "fulcrum/types.hpp"

#include <cstdint>
#include <string>
#include <string_view>

// Exact conversion between a broker's decimal strings and fulcrum's
// integers. Nothing here passes through a floating-point type.
//
// Broker prices are held as int64 ticks of $0.0001: US equity fills can be
// priced to four decimals (sub-penny price improvement), so that is the
// smallest unit that represents every fill exactly.
namespace fulcrum::broker::decimal {

inline constexpr std::int64_t kTicksPerDollar = 10'000;
inline constexpr int kPriceDecimals = 4;

// "123.4567" -> 1234567. Accepts an optional leading '-', digits, and an
// optional '.' followed by digits. Decimals past the fourth must be zeros
// ("185.070000" is fine, "1.00005" is not).
// Throws std::invalid_argument for malformed text or a value that isn't a
// whole number of ticks, and std::overflow_error if it doesn't fit int64.
Price parse_price(std::string_view text);

// Whole shares only: "100", "100.0" and "100.000000000" are 100; "1.5"
// throws std::invalid_argument. No sign. Throws std::overflow_error if the
// value doesn't fit Quantity.
Quantity parse_quantity(std::string_view text);

// Signed whole shares, for a position ("-10" is a short of 10).
std::int64_t parse_signed_quantity(std::string_view text);

// 1234567 -> "123.4567", 1230000 -> "123.00", 5 -> "0.0005". Two decimals
// when the price is a whole number of cents, four otherwise.
std::string format_price(Price ticks);

std::string format_quantity(Quantity quantity);

// Whether `ticks` is a limit price Alpaca accepts for a US equity: positive,
// a whole cent at or above $1.00, a whole $0.0001 below it.
bool is_legal_equity_limit(Price ticks);

} // namespace fulcrum::broker::decimal

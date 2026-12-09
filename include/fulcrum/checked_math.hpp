#pragma once

#include "fulcrum/types.hpp"

#include <cstdint>
#include <limits>
#include <stdexcept>

// Overflow-checked int64 arithmetic for money and positions.
//
// Signed overflow is undefined behavior in C++, so every operation checks
// *before* computing and throws std::overflow_error instead of wrapping.
// Portable on purpose: MSVC has no __int128 and no __builtin_*_overflow,
// so nothing here relies on a wider type.
namespace fulcrum::checked {

inline constexpr std::int64_t kMax = std::numeric_limits<std::int64_t>::max();
inline constexpr std::int64_t kMin = std::numeric_limits<std::int64_t>::min();

inline std::int64_t add(std::int64_t a, std::int64_t b) {
    if ((b > 0 && a > kMax - b) || (b < 0 && a < kMin - b)) {
        throw std::overflow_error("checked::add overflow");
    }
    return a + b;
}

inline std::int64_t sub(std::int64_t a, std::int64_t b) {
    if ((b < 0 && a > kMax + b) || (b > 0 && a < kMin + b)) {
        throw std::overflow_error("checked::sub overflow");
    }
    return a - b;
}

inline std::int64_t mul(std::int64_t a, std::int64_t b) {
    if (a == 0 || b == 0) return 0;
    if (a > 0) {
        if (b > 0 ? a > kMax / b : b < kMin / a) throw std::overflow_error("checked::mul overflow");
    } else {
        if (b > 0 ? a < kMin / b : b < kMax / a) throw std::overflow_error("checked::mul overflow");
    }
    return a * b;
}

inline std::int64_t neg(std::int64_t a) {
    if (a == kMin) throw std::overflow_error("checked::neg overflow");
    return -a;
}

// Quantity is unsigned; positions are signed. Anything above int64 max
// can't be represented as a position change, so it's rejected outright.
inline std::int64_t to_signed(Quantity q) {
    if (q > static_cast<Quantity>(kMax)) throw std::overflow_error("checked::to_signed overflow");
    return static_cast<std::int64_t>(q);
}

// Exactly a * num / den, truncated toward zero, for 0 <= num <= den and
// den > 0, without ever forming the full product a * num (which can
// overflow even when the result fits). Splits a = q*den + r, so
//   a * num / den = q*num + r*num/den,
// where |r| < den and num <= den keep r*num below den². q*num and r*num/den
// share a's sign, so truncating only the fractional part matches
// truncating the whole.
inline std::int64_t mul_div(std::int64_t a, std::int64_t num, std::int64_t den) {
    if (den <= 0 || num < 0 || num > den) {
        throw std::invalid_argument("checked::mul_div requires 0 <= num <= den and den > 0");
    }
    const std::int64_t q = a / den;
    const std::int64_t r = a % den;
    return add(mul(q, num), mul(r, num) / den);
}

} // namespace fulcrum::checked

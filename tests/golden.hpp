#pragma once

// Pinned replay hashes. A golden test replays a seeded session and checks
// its ReplayHash against the value here, so an internal change that alters
// any output (a trade, a cancel, a reject, the final book or ledger) fails.
//
// The values depend on the standard library, not on fulcrum:
// OrderGenerator uses std::uniform_int_distribution,
// std::exponential_distribution and std::bernoulli_distribution, which the
// C++ standard leaves implementation-defined. MSVC's STL and libstdc++
// may turn the same seed into different event streams, so each has its
// own value. Today, with these seeds, both give the same streams and so
// the same values, but nothing guarantees that will last.
//
// A missing value on either library is a failure, so a new pin can't be
// forgotten. Any other library has no values and the tests skip.
//
// Re-pinning is only right when behaviour is meant to change, or when a
// standard library update changes one of those distributions. In both
// cases the failure message prints the new value; say which one it was in
// the commit that updates it.

#include <gtest/gtest.h>

#include <cstdint>
#include <optional>
#include <ostream>

namespace fulcrum::test {

namespace golden {

#if defined(_MSVC_STL_VERSION)
inline constexpr const char* kLibrary = "MSVC STL";
inline constexpr bool kKnownLibrary = true;
inline constexpr std::optional<std::uint64_t> kVenueSession = 0x05c374538657a2daULL;
inline constexpr std::optional<std::uint64_t> kEngineSession = 0xe11a4e5f26d38dc0ULL;
#elif defined(__GLIBCXX__)
inline constexpr const char* kLibrary = "libstdc++";
inline constexpr bool kKnownLibrary = true;
inline constexpr std::optional<std::uint64_t> kVenueSession = 0x05c374538657a2daULL;
inline constexpr std::optional<std::uint64_t> kEngineSession = 0xe11a4e5f26d38dc0ULL;
#else
inline constexpr const char* kLibrary = "unknown standard library";
inline constexpr bool kKnownLibrary = false;
inline constexpr std::optional<std::uint64_t> kVenueSession = std::nullopt;
inline constexpr std::optional<std::uint64_t> kEngineSession = std::nullopt;
#endif

} // namespace golden

inline void expect_golden(std::uint64_t actual, std::optional<std::uint64_t> pinned, const char* name) {
    if (!pinned && golden::kKnownLibrary) {
        FAIL() << "No pinned " << name << " for " << golden::kLibrary << ". Actual: 0x" << std::hex << actual
               << "ULL. Pin it in tests/golden.hpp.";
    }
    if (!pinned) {
        GTEST_SKIP() << "No pinned " << name << " for " << golden::kLibrary << ". Actual: 0x" << std::hex
                     << actual << "ULL. Pin it in tests/golden.hpp.";
    }
    EXPECT_EQ(actual, *pinned) << name << " changed on " << golden::kLibrary << ": now 0x" << std::hex << actual
                               << "ULL, pinned 0x" << *pinned
                               << "ULL. If behaviour changed on purpose (or a standard library update changed "
                                  "a random distribution), re-pin it in tests/golden.hpp and say why in the commit.";
}

} // namespace fulcrum::test

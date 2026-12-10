#pragma once

// Times short regions of code for the benchmark harness. Never used by
// fulcrum_core, which reads no clock at all.
//
// Two timers:
// - Tsc: the CPU's time-stamp counter, read with RDTSCP and fenced so the
//   timed code can't leak outside the two reads. Used where the OS clock
//   is too coarse (Windows' steady_clock ticks every 100 ns on typical
//   machines). Only on x86-64, and only after checking the CPU supports
//   RDTSCP and has an invariant TSC; calibrated against steady_clock.
// - SteadyClock: std::chrono::steady_clock. Nanosecond resolution on Linux
//   (vDSO clock_gettime), so the default there.

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>

#if defined(_M_X64) || defined(__x86_64__)
#define FULCRUM_BENCH_X86_64 1
#if defined(_MSC_VER)
#include <intrin.h>
#else
#include <x86intrin.h>
#endif
#else
#define FULCRUM_BENCH_X86_64 0
#endif

namespace fulcrum::bench {

enum class TimerKind { Tsc, SteadyClock };

const char* to_string(TimerKind kind);

// The timer this platform should use by default: Tsc on Windows (when
// supported), SteadyClock elsewhere.
TimerKind default_timer_kind();

// Why the TSC can't be used here, or nullopt if it can: not x86-64, no
// RDTSCP, extended CPUID leaves too low, or a TSC that isn't invariant.
std::optional<std::string> tsc_unsupported_reason();

// The CPU's brand string from CPUID (x86-64), or "unknown".
std::string cpu_model();

// Pins the calling thread to one logical core so the TSC is read on one
// core throughout. Returns false if the OS refused.
bool pin_current_thread(unsigned core);

class Stopwatch {
public:
    // A reading taken by start(). `core` is what RDTSCP reports in
    // IA32_TSC_AUX (the OS puts the core number there); 0 for SteadyClock.
    struct Mark {
        std::uint64_t ticks;
        std::uint32_t core;
    };

    // Builds a stopwatch of the given kind. For Tsc, checks support and
    // calibrates twice over `calibration` each; throws std::runtime_error
    // if the TSC is unsupported or the two calibrations differ by more
    // than 0.5% (the clock speed was probably changing).
    static Stopwatch create(TimerKind kind,
                            std::chrono::milliseconds calibration = std::chrono::milliseconds(200));

    TimerKind kind() const { return kind_; }
    double ns_per_tick() const { return ns_per_tick_; }

    Mark start() const {
#if FULCRUM_BENCH_X86_64
        if (kind_ == TimerKind::Tsc) {
            // RDTSCP waits for every earlier instruction to finish before
            // it reads; the LFENCE after it stops the timed code from
            // starting before the read.
            unsigned aux = 0;
            const std::uint64_t t = __rdtscp(&aux);
            _mm_lfence();
            return {t, aux};
        }
#endif
        return {steady_now(), 0};
    }

    // Nanoseconds since `begin`, or nullopt if the thread moved to another
    // core in between (the two counters may not agree; the sample is
    // discarded by the caller and counted).
    std::optional<std::uint64_t> stop(Mark begin) const {
#if FULCRUM_BENCH_X86_64
        if (kind_ == TimerKind::Tsc) {
            unsigned aux = 0;
            const std::uint64_t t = __rdtscp(&aux);
            _mm_lfence();
            if (aux != begin.core) return std::nullopt;
            return to_ns(t - begin.ticks);
        }
#endif
        return steady_now() - begin.ticks;
    }

    std::uint64_t to_ns(std::uint64_t ticks) const {
        return static_cast<std::uint64_t>(static_cast<double>(ticks) * ns_per_tick_ + 0.5);
    }

private:
    Stopwatch(TimerKind kind, double ns_per_tick) : kind_(kind), ns_per_tick_(ns_per_tick) {}

    static std::uint64_t steady_now() {
        return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                              std::chrono::steady_clock::now().time_since_epoch())
                                              .count());
    }

    TimerKind kind_;
    double ns_per_tick_;
};

// What the harness prints about its timer, and what the README quotes.
struct ClockReport {
    TimerKind kind;
    double ns_per_tick;
    // The smallest non-zero difference seen between two back-to-back
    // readings, in ns: an upper bound on the timer's resolution.
    std::uint64_t resolution_ns;
    // Median duration of an empty timed region (start() then stop()),
    // in ns. It is included in every per-message number.
    std::uint64_t empty_region_median_ns;
    std::uint64_t samples;
    std::uint64_t migrated;
};

ClockReport self_test(const Stopwatch& stopwatch, std::uint64_t samples = 1'000'000);

} // namespace fulcrum::bench

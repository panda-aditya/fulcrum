#include "stopwatch.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#elif defined(__linux__)
#include <pthread.h>
#include <sched.h>
#endif

#if FULCRUM_BENCH_X86_64 && !defined(_MSC_VER)
#include <cpuid.h>
#endif

namespace fulcrum::bench {

namespace {

#if FULCRUM_BENCH_X86_64
// Returns {eax, ebx, ecx, edx} for CPUID leaf `leaf`, subleaf 0.
void cpuid(unsigned leaf, unsigned regs[4]) {
#if defined(_MSC_VER)
    int r[4];
    __cpuidex(r, static_cast<int>(leaf), 0);
    for (int i = 0; i < 4; ++i) regs[i] = static_cast<unsigned>(r[i]);
#else
    __cpuid_count(leaf, 0, regs[0], regs[1], regs[2], regs[3]);
#endif
}
#endif

// TSC ticks per steady_clock nanosecond, measured by spinning for `span`.
double calibrate(std::chrono::milliseconds span) {
#if FULCRUM_BENCH_X86_64
    using clock = std::chrono::steady_clock;
    unsigned aux = 0;
    const auto t0 = clock::now();
    const std::uint64_t c0 = __rdtscp(&aux);
    auto t1 = t0;
    while (t1 - t0 < span) t1 = clock::now();
    const std::uint64_t c1 = __rdtscp(&aux);
    const double ns = static_cast<double>(std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
    return ns / static_cast<double>(c1 - c0);
#else
    (void)span;
    return 1.0;
#endif
}

} // namespace

const char* to_string(TimerKind kind) {
    switch (kind) {
    case TimerKind::Tsc: return "TSC (rdtscp + lfence)";
    case TimerKind::SteadyClock: return "std::chrono::steady_clock";
    }
    return "unknown";
}

TimerKind default_timer_kind() {
#if defined(_WIN32)
    return tsc_unsupported_reason() ? TimerKind::SteadyClock : TimerKind::Tsc;
#else
    return TimerKind::SteadyClock;
#endif
}

std::optional<std::string> tsc_unsupported_reason() {
#if FULCRUM_BENCH_X86_64
    unsigned regs[4] = {};
    cpuid(0x80000000u, regs);
    const unsigned max_extended = regs[0];
    if (max_extended < 0x80000007u) return "CPUID extended leaves stop below 0x80000007";

    cpuid(0x80000001u, regs);
    if ((regs[3] & (1u << 27)) == 0) return "CPU has no RDTSCP instruction";

    cpuid(0x80000007u, regs);
    if ((regs[3] & (1u << 8)) == 0) return "TSC is not invariant (its rate may change with clock speed)";

    return std::nullopt;
#else
    return "not an x86-64 build";
#endif
}

std::string cpu_model() {
#if FULCRUM_BENCH_X86_64
    unsigned regs[4] = {};
    cpuid(0x80000000u, regs);
    if (regs[0] < 0x80000004u) return "unknown";
    std::string brand;
    for (unsigned leaf = 0x80000002u; leaf <= 0x80000004u; ++leaf) {
        cpuid(leaf, regs);
        for (unsigned r : regs) {
            for (int i = 0; i < 4; ++i) {
                const char c = static_cast<char>((r >> (8 * i)) & 0xff);
                if (c != '\0') brand.push_back(c);
            }
        }
    }
    const auto first = brand.find_first_not_of(' ');
    const auto last = brand.find_last_not_of(' ');
    return first == std::string::npos ? "unknown" : brand.substr(first, last - first + 1);
#else
    return "unknown";
#endif
}

bool pin_current_thread(unsigned core) {
    if (core >= 64) return false;
#if defined(_WIN32)
    return SetThreadAffinityMask(GetCurrentThread(), DWORD_PTR{1} << core) != 0;
#elif defined(__linux__)
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(core, &set);
    return pthread_setaffinity_np(pthread_self(), sizeof(set), &set) == 0;
#else
    return false;
#endif
}

Stopwatch Stopwatch::create(TimerKind kind, std::chrono::milliseconds calibration) {
    if (kind == TimerKind::SteadyClock) return Stopwatch(kind, 1.0);

    if (auto reason = tsc_unsupported_reason()) {
        throw std::runtime_error("Stopwatch: can't use the TSC: " + *reason);
    }
    const double first = calibrate(calibration);
    const double second = calibrate(calibration);
    if (!(first > 0.0 && second > 0.0) || std::fabs(first - second) / first > 0.005) {
        throw std::runtime_error("Stopwatch: TSC calibrations disagree by more than 0.5%; "
                                 "the clock speed was probably changing. Retry on an idle, plugged-in machine.");
    }
    return Stopwatch(kind, (first + second) / 2.0);
}

ClockReport self_test(const Stopwatch& stopwatch, std::uint64_t samples) {
    if (samples == 0) throw std::invalid_argument("self_test: samples must be positive");

    std::vector<std::uint64_t> durations;
    durations.reserve(static_cast<std::size_t>(samples));
    std::uint64_t migrated = 0;
    std::uint64_t resolution = std::numeric_limits<std::uint64_t>::max();

    for (std::uint64_t i = 0; i < samples; ++i) {
        const auto mark = stopwatch.start();
        const auto ns = stopwatch.stop(mark);
        if (!ns) {
            ++migrated;
            continue;
        }
        durations.push_back(*ns);
        if (*ns > 0) resolution = std::min(resolution, *ns);
    }

    ClockReport report{stopwatch.kind(), stopwatch.ns_per_tick(), 0, 0, samples, migrated};
    if (!durations.empty()) {
        const auto middle = durations.begin() + static_cast<std::ptrdiff_t>(durations.size() / 2);
        std::nth_element(durations.begin(), middle, durations.end());
        report.empty_region_median_ns = *middle;
    }
    report.resolution_ns = (resolution == std::numeric_limits<std::uint64_t>::max()) ? 0 : resolution;
    return report;
}

} // namespace fulcrum::bench

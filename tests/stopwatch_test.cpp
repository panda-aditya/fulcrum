#include "stopwatch.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <stdexcept>
#include <thread>

using namespace fulcrum::bench;

namespace {

// A 20 ms sleep, timed. Sleeps never end early, and 2 s is far beyond any
// scheduler delay, so only a broken timer fails this.
void expect_measures_a_sleep(const Stopwatch& sw) {
    for (int attempt = 0; attempt < 3; ++attempt) {
        const auto mark = sw.start();
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        const auto ns = sw.stop(mark);
        if (!ns) continue; // moved core mid-sleep; try again
        EXPECT_GE(*ns, 19'000'000u);
        EXPECT_LT(*ns, 2'000'000'000u);
        return;
    }
    FAIL() << "thread changed core on every attempt";
}

} // namespace

TEST(StopwatchTest, SteadyClock_MeasuresASleep) {
    expect_measures_a_sleep(Stopwatch::create(TimerKind::SteadyClock));
}

TEST(StopwatchTest, Tsc_MeasuresASleepWhenSupported) {
    if (auto reason = tsc_unsupported_reason()) GTEST_SKIP() << *reason;
    pin_current_thread(0);
    Stopwatch sw = [] {
        // On a busy machine the clock speed can shift during calibration;
        // the stopwatch refuses that, so allow a couple of retries.
        for (int attempt = 0;; ++attempt) {
            try {
                return Stopwatch::create(TimerKind::Tsc, std::chrono::milliseconds(100));
            } catch (const std::runtime_error&) {
                if (attempt == 2) throw;
            }
        }
    }();
    EXPECT_GT(sw.ns_per_tick(), 0.0);
    expect_measures_a_sleep(sw);
}

TEST(StopwatchTest, Tsc_RefusedWithAReasonWhenUnsupported) {
    if (!tsc_unsupported_reason()) GTEST_SKIP() << "TSC is supported here";
    EXPECT_THROW(Stopwatch::create(TimerKind::Tsc), std::runtime_error);
}

TEST(StopwatchTest, SelfTest_ReportsOverheadAndResolution) {
    const auto report = self_test(Stopwatch::create(default_timer_kind(), std::chrono::milliseconds(100)), 20'000);
    EXPECT_EQ(report.samples, 20'000u);
    EXPECT_LE(report.migrated, report.samples);
    // An empty timed region costs something, but far less than a millisecond.
    EXPECT_LT(report.empty_region_median_ns, 1'000'000u);
    EXPECT_LT(report.resolution_ns, 1'000'000u);
}

TEST(StopwatchTest, SelfTest_ZeroSamples_Throws) {
    EXPECT_THROW(self_test(Stopwatch::create(TimerKind::SteadyClock), 0), std::invalid_argument);
}

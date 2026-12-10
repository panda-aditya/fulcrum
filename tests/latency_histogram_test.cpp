#include "latency_histogram.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <random>
#include <stdexcept>

using fulcrum::bench::LatencyHistogram;

TEST(LatencyHistogramTest, Empty_ReportsZeros) {
    LatencyHistogram h;
    EXPECT_EQ(h.count(), 0u);
    EXPECT_EQ(h.overflow_count(), 0u);
    EXPECT_EQ(h.min(), 0u);
    EXPECT_EQ(h.max(), 0u);
    EXPECT_EQ(h.mean(), 0.0);
    const auto p = h.percentile(99.0);
    EXPECT_EQ(p.ns, 0u);
    EXPECT_FALSE(p.beyond_range);
}

TEST(LatencyHistogramTest, PercentileOutsideZeroToHundred_Throws) {
    LatencyHistogram h;
    h.record(5);
    EXPECT_THROW(h.percentile(-0.1), std::invalid_argument);
    EXPECT_THROW(h.percentile(100.1), std::invalid_argument);
}

TEST(LatencyHistogramTest, ZeroNanoseconds_IsCountedExactly) {
    LatencyHistogram h;
    for (int i = 0; i < 10; ++i) h.record(0);
    h.record(3);
    EXPECT_EQ(h.count(), 11u);
    EXPECT_EQ(h.min(), 0u);
    EXPECT_EQ(h.percentile(50).ns, 0u);
    EXPECT_EQ(h.percentile(100).ns, 3u);
}

TEST(LatencyHistogramTest, SingleRepeatedValue_EveryPercentileIsThatValue) {
    LatencyHistogram h;
    for (int i = 0; i < 1000; ++i) h.record(12'345);
    for (double p : {0.0, 1.0, 50.0, 99.0, 99.99, 100.0}) {
        // The bucket's upper edge is capped at the observed maximum, so an
        // exact value comes back exactly.
        EXPECT_EQ(h.percentile(p).ns, 12'345u) << "p" << p;
    }
    EXPECT_EQ(h.mean(), 12'345.0);
}

TEST(LatencyHistogramTest, UniformOneToThousand_PercentilesWithinOnePercent) {
    LatencyHistogram h;
    for (std::uint64_t v = 1; v <= 1000; ++v) h.record(v);
    EXPECT_EQ(h.count(), 1000u);
    EXPECT_EQ(h.min(), 1u);
    EXPECT_EQ(h.max(), 1000u);
    EXPECT_DOUBLE_EQ(h.mean(), 500.5);

    for (double p : {1.0, 10.0, 25.0, 50.0, 90.0, 99.0, 99.9, 100.0}) {
        const auto exact = static_cast<std::uint64_t>(p * 10.0); // the p-th percentile of 1..1000
        const auto got = h.percentile(p).ns;
        EXPECT_GE(got, exact) << "p" << p << " must never under-report";
        EXPECT_LE(static_cast<double>(got), static_cast<double>(exact) * 1.01) << "p" << p;
    }
    // Below 256, values are exact.
    EXPECT_EQ(h.percentile(10.0).ns, 100u);
    EXPECT_EQ(h.percentile(25.0).ns, 250u);
}

TEST(LatencyHistogramTest, BucketEdges_ValuesLandInTheRightBucket) {
    // 0..255 are exact.
    EXPECT_EQ(LatencyHistogram::bucket_index(255), 255u);
    EXPECT_EQ(LatencyHistogram::bucket_upper(255), 255u);
    // 256..257 share the first two-wide bucket.
    EXPECT_EQ(LatencyHistogram::bucket_index(256), 256u);
    EXPECT_EQ(LatencyHistogram::bucket_index(257), 256u);
    EXPECT_EQ(LatencyHistogram::bucket_index(258), 257u);
    EXPECT_EQ(LatencyHistogram::bucket_upper(256), 257u);
    // Each power of two starts a new set of buckets.
    for (unsigned octave = 8; octave <= 33; ++octave) {
        const std::uint64_t lower = 1ULL << octave;
        const auto index = LatencyHistogram::bucket_index(lower);
        EXPECT_EQ(LatencyHistogram::bucket_index(lower - 1) + 1, index) << "octave " << octave;
        EXPECT_GE(LatencyHistogram::bucket_upper(index), lower);
        EXPECT_LT(LatencyHistogram::bucket_upper(index - 1), lower);
    }
    EXPECT_LT(LatencyHistogram::bucket_index(LatencyHistogram::kMaxTrackable), LatencyHistogram::bucket_count());
}

TEST(LatencyHistogramTest, RelativeErrorStaysUnderOnePercentAcrossTheRange) {
    std::mt19937_64 rng(7);
    for (int i = 0; i < 200'000; ++i) {
        // Spread across every power of two up to 10 s.
        const unsigned octave = static_cast<unsigned>(rng() % 34);
        std::uint64_t v = (1ULL << octave) + rng() % (1ULL << octave);
        if (v > LatencyHistogram::kMaxTrackable) v = LatencyHistogram::kMaxTrackable;
        const auto upper = LatencyHistogram::bucket_upper(LatencyHistogram::bucket_index(v));
        ASSERT_GE(upper, v);
        ASSERT_LE(static_cast<double>(upper - v), static_cast<double>(v) * 0.01) << v;
    }
}

TEST(LatencyHistogramTest, Overflow_IsCountedAndNeverReportedAsTheRangeLimit) {
    LatencyHistogram h;
    for (int i = 0; i < 98; ++i) h.record(100);
    h.record(LatencyHistogram::kMaxTrackable + 1'000'000'000); // 11 s
    h.record(LatencyHistogram::kMaxTrackable + 5'000'000'000); // 15 s

    EXPECT_EQ(h.count(), 100u);
    EXPECT_EQ(h.overflow_count(), 2u);
    EXPECT_EQ(h.max(), 15'000'000'000u);

    const auto p50 = h.percentile(50);
    EXPECT_EQ(p50.ns, 100u);
    EXPECT_FALSE(p50.beyond_range);

    // p99 is the 99th of 100 samples: the 11 s one, beyond the range. It
    // must come back as the observed maximum, flagged, never as 10 s.
    const auto p99 = h.percentile(99);
    EXPECT_TRUE(p99.beyond_range);
    EXPECT_EQ(p99.ns, 15'000'000'000u);
    EXPECT_GT(p99.ns, LatencyHistogram::kMaxTrackable);
}

TEST(LatencyHistogramTest, Merge_EqualsRecordingEverythingInOne) {
    std::mt19937_64 rng(11);
    LatencyHistogram a, b, all;
    for (int i = 0; i < 50'000; ++i) {
        const std::uint64_t v = rng() % 2'000'000;
        ((i % 3 == 0) ? a : b).record(v);
        all.record(v);
    }
    a.record(LatencyHistogram::kMaxTrackable * 2);
    all.record(LatencyHistogram::kMaxTrackable * 2);

    LatencyHistogram merged;
    merged.merge(a);
    merged.merge(b);
    merged.merge(LatencyHistogram{}); // merging an empty one changes nothing

    EXPECT_EQ(merged.count(), all.count());
    EXPECT_EQ(merged.overflow_count(), all.overflow_count());
    EXPECT_EQ(merged.min(), all.min());
    EXPECT_EQ(merged.max(), all.max());
    EXPECT_DOUBLE_EQ(merged.mean(), all.mean());
    for (double p : {0.0, 50.0, 90.0, 99.0, 99.9, 99.99, 100.0}) {
        EXPECT_EQ(merged.percentile(p).ns, all.percentile(p).ns) << "p" << p;
        EXPECT_EQ(merged.percentile(p).beyond_range, all.percentile(p).beyond_range) << "p" << p;
    }
}

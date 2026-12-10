#pragma once

#include <cstdint>
#include <vector>

namespace fulcrum::bench {

// A latency histogram in nanoseconds, in the style of HdrHistogram.
//
// Values 0..255 each get their own bucket, so they are exact (0 included:
// two equal clock readings give 0 ns). Above that, every power of two is
// split into 128 equal buckets, so a bucket is never wider than 1/128 of
// its lower bound: under 0.8% relative error. The range ends at
// kMaxTrackable (10 s). A larger value is counted in overflow_count() and
// kept out of the buckets, never dropped.
//
// Storage is allocated once in the constructor; record() never allocates.
class LatencyHistogram {
public:
    static constexpr std::uint64_t kMaxTrackable = 10'000'000'000ULL; // 10 s in ns

    // A percentile result. `ns` is an upper bound for the true value, so
    // it never under-reports: the upper edge of the bucket it falls in,
    // capped at the largest value recorded. When `beyond_range` is set,
    // the percentile falls among values above kMaxTrackable; `ns` is then
    // the largest value recorded and the true value lies between
    // kMaxTrackable and `ns`.
    struct Percentile {
        std::uint64_t ns = 0;
        bool beyond_range = false;
    };

    LatencyHistogram();

    void record(std::uint64_t ns);
    void merge(const LatencyHistogram& other);

    // `p` in [0, 100]. Throws std::invalid_argument outside that range.
    // An empty histogram returns {0, false}.
    Percentile percentile(double p) const;

    std::uint64_t count() const { return count_; }
    std::uint64_t overflow_count() const { return overflow_count_; }
    std::uint64_t min() const { return count_ == 0 ? 0 : min_; } // exact
    std::uint64_t max() const { return max_; }                     // exact
    double mean() const;                                           // exact sum / count; 0 when empty

    // Bucket layout, exposed for tests.
    static std::size_t bucket_index(std::uint64_t ns);
    static std::uint64_t bucket_upper(std::size_t index);
    static std::size_t bucket_count();

private:
    std::vector<std::uint64_t> buckets_;
    std::uint64_t count_ = 0;
    std::uint64_t overflow_count_ = 0;
    std::uint64_t min_ = 0;
    std::uint64_t max_ = 0;
    long double sum_ = 0;
};

} // namespace fulcrum::bench

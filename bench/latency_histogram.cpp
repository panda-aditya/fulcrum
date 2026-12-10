#include "latency_histogram.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <stdexcept>

namespace fulcrum::bench {

namespace {

constexpr unsigned kSubBucketBits = 7;                              // 128 buckets per power of two
constexpr std::uint64_t kSubBuckets = 1ULL << kSubBucketBits;       // 128
constexpr std::uint64_t kExactLimit = 2 * kSubBuckets;              // 0..255 are exact
constexpr unsigned kFirstOctave = kSubBucketBits + 1;               // 2^8 = 256
constexpr unsigned kLastOctave = 33;                                // 2^33 <= 10 s < 2^34

static_assert((1ULL << kLastOctave) <= LatencyHistogram::kMaxTrackable);
static_assert(LatencyHistogram::kMaxTrackable < (1ULL << (kLastOctave + 1)));

} // namespace

std::size_t LatencyHistogram::bucket_count() {
    return static_cast<std::size_t>(kExactLimit + (kLastOctave - kFirstOctave + 1) * kSubBuckets);
}

std::size_t LatencyHistogram::bucket_index(std::uint64_t ns) {
    if (ns < kExactLimit) return static_cast<std::size_t>(ns);
    const unsigned octave = static_cast<unsigned>(std::bit_width(ns)) - 1; // >= 8
    const unsigned shift = octave - kSubBucketBits;
    const std::uint64_t sub = (ns >> shift) - kSubBuckets; // 0..127
    return static_cast<std::size_t>(kExactLimit + (octave - kFirstOctave) * kSubBuckets + sub);
}

std::uint64_t LatencyHistogram::bucket_upper(std::size_t index) {
    if (index < kExactLimit) return index;
    const std::uint64_t offset = index - kExactLimit;
    const unsigned octave = kFirstOctave + static_cast<unsigned>(offset / kSubBuckets);
    const unsigned shift = octave - kSubBucketBits;
    const std::uint64_t lower = (kSubBuckets + offset % kSubBuckets) << shift;
    return lower + (1ULL << shift) - 1;
}

LatencyHistogram::LatencyHistogram() : buckets_(bucket_count(), 0) {}

void LatencyHistogram::record(std::uint64_t ns) {
    if (count_ == 0 || ns < min_) min_ = ns;
    if (ns > max_) max_ = ns;
    ++count_;
    sum_ += static_cast<long double>(ns);
    if (ns > kMaxTrackable) {
        ++overflow_count_;
        return;
    }
    ++buckets_[bucket_index(ns)];
}

void LatencyHistogram::merge(const LatencyHistogram& other) {
    if (other.count_ == 0) return;
    for (std::size_t i = 0; i < buckets_.size(); ++i) buckets_[i] += other.buckets_[i];
    min_ = (count_ == 0) ? other.min_ : std::min(min_, other.min_);
    max_ = std::max(max_, other.max_);
    count_ += other.count_;
    overflow_count_ += other.overflow_count_;
    sum_ += other.sum_;
}

LatencyHistogram::Percentile LatencyHistogram::percentile(double p) const {
    if (!(p >= 0.0 && p <= 100.0)) {
        throw std::invalid_argument("LatencyHistogram::percentile: p must be in [0, 100]");
    }
    if (count_ == 0) return {};

    // The rank of the sample at this percentile, 1-based: the smallest
    // sample with at least p% of all samples at or below it.
    const auto rank = std::max<std::uint64_t>(
        1, static_cast<std::uint64_t>(std::ceil(p / 100.0 * static_cast<double>(count_))));

    std::uint64_t seen = 0;
    for (std::size_t i = 0; i < buckets_.size(); ++i) {
        seen += buckets_[i];
        if (seen >= rank) return {std::min(bucket_upper(i), max_), false};
    }
    // Every bucketed sample is below the rank: it falls among the overflow.
    return {max_, true};
}

double LatencyHistogram::mean() const {
    return count_ == 0 ? 0.0 : static_cast<double>(sum_ / static_cast<long double>(count_));
}

} // namespace fulcrum::bench

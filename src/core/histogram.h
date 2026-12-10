#pragma once

#include <bit>
#include <cstdint>
#include <vector>

namespace basin {

// Latency histogram with a fixed relative error.
//
// Values up to 32 get one bucket each; above that every power of two is
// split into 32 equal buckets, so a reported quantile is within about 3%
// of the true value for anything from nanoseconds to hours. Recording is
// a couple of bit operations and merging is a vector add, which is all a
// per-window p99 needs.
class Histogram {
 public:
  void record(std::int64_t value) {
    const std::size_t i = index(value < 0 ? 0 : static_cast<std::uint64_t>(value));
    if (i >= counts_.size()) counts_.resize(i + 1);
    ++counts_[i];
    ++total_;
  }

  void merge(const Histogram& other) {
    if (other.counts_.size() > counts_.size()) counts_.resize(other.counts_.size());
    for (std::size_t i = 0; i < other.counts_.size(); ++i) counts_[i] += other.counts_[i];
    total_ += other.total_;
  }

  std::uint64_t count() const { return total_; }

  // Smallest recorded bucket whose cumulative count reaches fraction q of
  // all samples, reported as the bucket's upper edge. 0 if empty.
  std::int64_t quantile(double q) const {
    if (total_ == 0) return 0;
    const double target = q * static_cast<double>(total_);
    std::uint64_t seen = 0;
    for (std::size_t i = 0; i < counts_.size(); ++i) {
      seen += counts_[i];
      if (static_cast<double>(seen) >= target) return static_cast<std::int64_t>(upper_edge(i));
    }
    return static_cast<std::int64_t>(upper_edge(counts_.size() - 1));
  }

 private:
  static constexpr int kSubBits = 5;                  // 32 buckets per octave
  static constexpr std::uint64_t kSub = 1u << kSubBits;

  static std::size_t index(std::uint64_t v) {
    if (v < kSub) return v;
    const int shift = std::bit_width(v) - 1 - kSubBits;
    return (static_cast<std::size_t>(shift) + 1) * kSub + ((v >> shift) - kSub);
  }

  static std::uint64_t upper_edge(std::size_t i) {
    if (i < kSub) return i;
    const std::size_t shift = i / kSub - 1;
    return ((kSub + i % kSub + 1) << shift) - 1;
  }

  std::vector<std::uint64_t> counts_;
  std::uint64_t total_ = 0;
};

}  // namespace basin

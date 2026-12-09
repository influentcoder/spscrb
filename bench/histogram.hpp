// Log-linear latency histogram (HDR-style) in TSC cycles.
//
// Values below 256 are recorded exactly. Above that, every power-of-two range
// is split into 128 buckets, so the relative error is below 0.8%. The whole
// table is ~59 KB and is pre-touched, so recording is one increment on an
// already-resident line and never allocates.
#pragma once

#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstring>
#include <vector>

namespace bench {

class Histogram {
  static constexpr int kSubBits = 7;                         // 128 sub-buckets
  static constexpr std::uint64_t kExact = 1u << (kSubBits + 1);  // 256
  static constexpr int kBuckets = int(kExact) + (63 - kSubBits - 1 + 1) * (1 << kSubBits);

 public:
  Histogram() : counts_(kBuckets, 0) {}

  [[gnu::always_inline]] void record(std::uint64_t v) noexcept {
    counts_[index(v)]++;
    total_++;
    sum_ += v;
    if (v < min_) min_ = v;
    if (v > max_) max_ = v;
  }

  std::uint64_t count() const noexcept { return total_; }
  std::uint64_t min() const noexcept { return total_ ? min_ : 0; }
  std::uint64_t max() const noexcept { return max_; }
  double mean() const noexcept { return total_ ? double(sum_) / double(total_) : 0.0; }

  // Value at quantile q in [0, 1] (midpoint of the containing bucket; the
  // exact min/max are returned at the ends).
  double quantile(double q) const noexcept {
    if (total_ == 0) return 0;
    if (q <= 0) return double(min_);
    if (q >= 1) return double(max_);
    const std::uint64_t rank = std::uint64_t(q * double(total_ - 1)) + 1;
    std::uint64_t seen = 0;
    for (int i = 0; i < kBuckets; ++i) {
      seen += counts_[i];
      if (seen >= rank) {
        const double v = bucket_mid(i);
        return std::clamp(v, double(min_), double(max_));
      }
    }
    return double(max_);
  }

  void merge(const Histogram& o) {
    for (int i = 0; i < kBuckets; ++i) counts_[i] += o.counts_[i];
    total_ += o.total_;
    sum_ += o.sum_;
    min_ = std::min(min_, o.min_);
    max_ = std::max(max_, o.max_);
  }

 private:
  static int index(std::uint64_t v) noexcept {
    if (v < kExact) return int(v);
    const int e = 63 - std::countl_zero(v);  // >= kSubBits + 1
    const int shift = e - kSubBits;
    const int sub = int(v >> shift) - (1 << kSubBits);  // [0, 128)
    return int(kExact) + (e - kSubBits - 1) * (1 << kSubBits) + sub;
  }
  static double bucket_mid(int i) noexcept {
    if (i < int(kExact)) return double(i);
    const int j = i - int(kExact);
    const int e = j / (1 << kSubBits) + kSubBits + 1;
    const int sub = j % (1 << kSubBits);
    const int shift = e - kSubBits;
    const double lo = double((std::uint64_t((1 << kSubBits) + sub)) << shift);
    return lo + double(std::uint64_t(1) << shift) / 2.0 - 0.5;
  }

  std::vector<std::uint64_t> counts_;
  std::uint64_t total_ = 0;
  std::uint64_t sum_ = 0;
  std::uint64_t min_ = ~std::uint64_t(0);
  std::uint64_t max_ = 0;
};

}  // namespace bench

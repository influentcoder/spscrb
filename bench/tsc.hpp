// Time-stamp counter helpers. Assumes an invariant TSC that is synchronised
// across cores (true on every modern Intel/AMD part; check `constant_tsc` and
// `nonstop_tsc` in /proc/cpuinfo).
#pragma once

#include <x86intrin.h>

#include <chrono>
#include <cstdint>
#include <ctime>

namespace bench {

// Cheap timestamp: no ordering guarantees. Use for pacing and one-way stamps.
[[gnu::always_inline]] inline std::uint64_t rdtsc() noexcept { return __rdtsc(); }

// Timestamp that cannot start before earlier instructions finish
// (start of a measured interval).
[[gnu::always_inline]] inline std::uint64_t tsc_begin() noexcept {
  _mm_lfence();
  const std::uint64_t t = __rdtsc();
  _mm_lfence();
  return t;
}

// Timestamp taken after earlier instructions finish and before later ones
// start (end of a measured interval).
[[gnu::always_inline]] inline std::uint64_t tsc_end() noexcept {
  unsigned aux;
  const std::uint64_t t = __rdtscp(&aux);
  _mm_lfence();
  return t;
}

inline std::uint64_t monotonic_raw_ns() noexcept {
  timespec ts;
  clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
  return std::uint64_t(ts.tv_sec) * 1'000'000'000ull + std::uint64_t(ts.tv_nsec);
}

// Measures TSC ticks per nanosecond against CLOCK_MONOTONIC_RAW.
inline double calibrate_tsc_ghz(std::uint64_t duration_ns = 200'000'000) {
  const std::uint64_t t0 = monotonic_raw_ns();
  const std::uint64_t c0 = tsc_begin();
  while (monotonic_raw_ns() - t0 < duration_ns) {
  }
  const std::uint64_t c1 = tsc_end();
  const std::uint64_t t1 = monotonic_raw_ns();
  return double(c1 - c0) / double(t1 - t0);
}

}  // namespace bench

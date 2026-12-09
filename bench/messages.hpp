// Message types used by the benchmarks and stress tests.
//
//  * Msg8  : a single 64-bit word (the usual like-for-like comparison).
//  * Msg64 : one full cache line, the realistic "order / market data" size.
//
// Every message carries a sequence number and a timestamp. Payload words are
// never zero, because some designs (e.g. atomic_queue's AtomicQueue) reserve
// zero as the "empty slot" marker.
#pragma once

#include <cstdint>
#include <type_traits>

namespace bench {

using Msg8 = std::uint64_t;

struct alignas(64) Msg64 {
  std::uint64_t seq;
  std::uint64_t tsc;
  std::uint64_t data[6];
};
static_assert(sizeof(Msg64) == 64 && std::is_trivially_copyable_v<Msg64>);

template <class M>
struct MsgTraits;

// Msg8 has room for only one field: benchmarks choose whether it carries the
// sequence number (throughput / ping-pong) or the timestamp (latency under
// load, where timestamps are strictly increasing so order is still checked).
template <>
struct MsgTraits<Msg8> {
  static constexpr const char* name = "8";
  static Msg8 make(std::uint64_t seq, std::uint64_t tsc) noexcept {
    return tsc ? tsc : seq;
  }
  static std::uint64_t seq(const Msg8& m) noexcept { return m; }
  static std::uint64_t tsc(const Msg8& m) noexcept { return m; }
  static bool intact(const Msg8& m) noexcept { return m != 0; }
};

template <>
struct MsgTraits<Msg64> {
  static constexpr const char* name = "64";
  static Msg64 make(std::uint64_t seq, std::uint64_t tsc) noexcept {
    Msg64 m;
    m.seq = seq;
    m.tsc = tsc;
    for (int i = 0; i < 6; ++i) m.data[i] = seq * 0x9E3779B97F4A7C15ull + std::uint64_t(i) + 1;
    return m;
  }
  static std::uint64_t seq(const Msg64& m) noexcept { return m.seq; }
  static std::uint64_t tsc(const Msg64& m) noexcept { return m.tsc; }
  // Detects torn or stale copies: every word is derived from seq.
  static bool intact(const Msg64& m) noexcept {
    for (int i = 0; i < 6; ++i)
      if (m.data[i] != m.seq * 0x9E3779B97F4A7C15ull + std::uint64_t(i) + 1) return false;
    return m.seq != 0;
  }
};

}  // namespace bench

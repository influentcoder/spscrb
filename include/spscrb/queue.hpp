// spscrb: single-producer / single-consumer ring buffer.
//
// v0: the "classic" cached-index design, used as our own starting point.
// It is deliberately close to the best-known baselines (rigtorp, folly) and is
// expected to roughly match them; later designs are measured against it.
//
//  * Capacity is a compile-time power of two: the wrap mask is an immediate.
//  * Storage lives inline in the object, so both sides address slots relative
//    to `this` with no pointer load.
//  * Indices are free-running 64-bit counters (never wrapped), so full and
//    empty are told apart without reserving a slot.
//  * Each side keeps a private cache of the other side's index and only reads
//    the shared one when the cache says "full" / "empty".
//  * Producer state, consumer state and the slot array each start on their own
//    128-byte block (a pair of 64-byte lines, because Intel's adjacent-line
//    prefetcher fetches lines in pairs).
//
// Thread safety: exactly one thread may call the producer functions and
// exactly one (other) thread may call the consumer functions.
#pragma once

#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace spscrb {

// Distance two independently written variables should be apart to avoid false
// sharing on x86-64 (two cache lines because of the adjacent-line prefetcher).
inline constexpr std::size_t kDestructiveRange = 128;

template <class T, std::size_t Capacity>
class Queue {
  static_assert(Capacity >= 2 && std::has_single_bit(Capacity),
                "Capacity must be a power of two >= 2");
  static_assert(std::is_trivially_copyable_v<T>,
                "T must be trivially copyable");
  static_assert(std::is_default_constructible_v<T>);

  static constexpr std::uint64_t kMask = Capacity - 1;

 public:
  using value_type = T;
  static constexpr std::size_t capacity() noexcept { return Capacity; }

  Queue() noexcept = default;
  Queue(const Queue&) = delete;
  Queue& operator=(const Queue&) = delete;

  // Producer: copy `v` into the queue. Returns false if the queue is full.
  [[gnu::always_inline]] bool try_push(const T& v) noexcept {
    const std::uint64_t head = prod_.head.load(std::memory_order_relaxed);
    if (head - prod_.tail_cache == Capacity) [[unlikely]] {
      prod_.tail_cache = cons_.tail.load(std::memory_order_acquire);
      if (head - prod_.tail_cache == Capacity) return false;
    }
    slots_[head & kMask] = v;
    prod_.head.store(head + 1, std::memory_order_release);
    return true;
  }

  // Consumer: move the oldest element into `out`. Returns false if empty.
  [[gnu::always_inline]] bool try_pop(T& out) noexcept {
    const std::uint64_t tail = cons_.tail.load(std::memory_order_relaxed);
    if (tail == cons_.head_cache) [[unlikely]] {
      cons_.head_cache = prod_.head.load(std::memory_order_acquire);
      if (tail == cons_.head_cache) return false;
    }
    out = slots_[tail & kMask];
    cons_.tail.store(tail + 1, std::memory_order_release);
    return true;
  }

 private:
  struct alignas(kDestructiveRange) ProducerSide {
    std::atomic<std::uint64_t> head{0};  // next slot to write; read by consumer
    std::uint64_t tail_cache{0};         // producer's view of cons_.tail
  };
  struct alignas(kDestructiveRange) ConsumerSide {
    std::atomic<std::uint64_t> tail{0};  // next slot to read; read by producer
    std::uint64_t head_cache{0};         // consumer's view of prod_.head
  };

  ProducerSide prod_;
  ConsumerSide cons_;
  alignas(kDestructiveRange) T slots_[Capacity];
};

}  // namespace spscrb

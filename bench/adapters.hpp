// Uniform wrappers around every queue under test.
//
// Each adapter is `template <class T, std::size_t Cap> struct X` with:
//   static constexpr bool available;   // false => skipped (dependency missing
//                                      //          or type unsupported)
//   static constexpr const char* name;
//   bool try_push(const T&);           // producer, non-blocking
//   bool try_pop(T&);                  // consumer, non-blocking
// and room for at least Cap elements. Adapters are always heap-allocated.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
#include <stdexcept>
#include <type_traits>

#include "messages.hpp"
#include "spscrb/queue.hpp"

#include <atomic_queue/atomic_queue.h>
#include <folly/ProducerConsumerQueue.h>
#include <readerwriterqueue.h>
#include <rigtorp/SPSCQueue.h>

#if SPSCRB_HAVE_BOOST
#include <boost/lockfree/spsc_queue.hpp>
#endif
#if SPSCRB_HAVE_DPDK
#include <rte_ring.h>
#include <rte_ring_elem.h>
#endif

namespace bench {

#define BENCH_ADAPTER_INLINE [[gnu::always_inline]] inline

// ---------------------------------------------------------------- ours ----
template <class T, std::size_t Cap>
struct SpscrbV0 {
  static constexpr bool available = true;
  static constexpr const char* name = "spscrb_v0";
  spscrb::Queue<T, Cap> q;
  BENCH_ADAPTER_INLINE bool try_push(const T& v) { return q.try_push(v); }
  BENCH_ADAPTER_INLINE bool try_pop(T& v) { return q.try_pop(v); }
};

// ------------------------------------------------------------- rigtorp ----
template <class T, std::size_t Cap>
struct Rigtorp {
  static constexpr bool available = true;
  static constexpr const char* name = "rigtorp";
  rigtorp::SPSCQueue<T> q{Cap};
  BENCH_ADAPTER_INLINE bool try_push(const T& v) { return q.try_push(v); }
  BENCH_ADAPTER_INLINE bool try_pop(T& v) { return q.try_pop(v); }
};

// --------------------------------------------------------------- folly ----
template <class T, std::size_t Cap>
struct Folly {
  static constexpr bool available = true;
  static constexpr const char* name = "folly";
  folly::ProducerConsumerQueue<T> q{std::uint32_t(Cap)};
  BENCH_ADAPTER_INLINE bool try_push(const T& v) { return q.write(v); }
  BENCH_ADAPTER_INLINE bool try_pop(T& v) { return q.read(v); }
};

// ---------------------------------------------------------- moodycamel ----
// ReaderWriterQueue is unbounded (a linked list of ring blocks); try_enqueue
// never allocates, so with the initial reservation it behaves as bounded.
template <class T, std::size_t Cap>
struct Moodycamel {
  static constexpr bool available = true;
  static constexpr const char* name = "moodycamel";
  moodycamel::ReaderWriterQueue<T> q{Cap};
  BENCH_ADAPTER_INLINE bool try_push(const T& v) { return q.try_enqueue(v); }
  BENCH_ADAPTER_INLINE bool try_pop(T& v) { return q.try_dequeue(v); }
};

// -------------------------------------------------------- atomic_queue ----
// AtomicQueue: slot-sentinel design (zero = empty), only for atomic-sized T.
template <class T, std::size_t Cap>
struct AtomicQueueNil {
  static constexpr bool available = std::is_same_v<T, Msg8>;
  static constexpr const char* name = "atomic_queue";
  using Q = atomic_queue::AtomicQueue<std::conditional_t<available, T, std::uint64_t>,
                                      unsigned(Cap), 0, /*MINIMIZE_CONTENTION=*/true,
                                      /*MAXIMIZE_THROUGHPUT=*/true, /*TOTAL_ORDER=*/false,
                                      /*SPSC=*/true>;
  Q q;
  BENCH_ADAPTER_INLINE bool try_push(const T& v) {
    if constexpr (available) return q.try_push(v);
    return false;
  }
  BENCH_ADAPTER_INLINE bool try_pop(T& v) {
    if constexpr (available) return q.try_pop(v);
    return false;
  }
};

// AtomicQueue2: per-slot state word, any T.
template <class T, std::size_t Cap>
struct AtomicQueue2 {
  static constexpr bool available = true;
  static constexpr const char* name = "atomic_queue2";
  atomic_queue::AtomicQueue2<T, unsigned(Cap), /*MINIMIZE_CONTENTION=*/true,
                             /*MAXIMIZE_THROUGHPUT=*/true, /*TOTAL_ORDER=*/false,
                             /*SPSC=*/true>
      q;
  BENCH_ADAPTER_INLINE bool try_push(const T& v) { return q.try_push(T(v)); }
  BENCH_ADAPTER_INLINE bool try_pop(T& v) { return q.try_pop(v); }
};

// --------------------------------------------------------------- boost ----
#if SPSCRB_HAVE_BOOST
template <class T, std::size_t Cap>
struct Boost {
  static constexpr bool available = true;
  static constexpr const char* name = "boost";
  // Compile-time capacity variant (capacity<Cap> stores Cap elements).
  boost::lockfree::spsc_queue<T, boost::lockfree::capacity<Cap>> q;
  BENCH_ADAPTER_INLINE bool try_push(const T& v) { return q.push(v); }
  BENCH_ADAPTER_INLINE bool try_pop(T& v) { return q.pop(v); }
};
#else
template <class T, std::size_t Cap>
struct Boost {
  static constexpr bool available = false;
  static constexpr const char* name = "boost";
  bool try_push(const T&) { return false; }
  bool try_pop(T&) { return false; }
};
#endif

// ---------------------------------------------------------------- DPDK ----
#if SPSCRB_HAVE_DPDK
// rte_ring in single-producer / single-consumer mode, using the element API
// so that messages are stored inline (not as pointers). The ring lives in
// ordinary cache-line-aligned memory; no EAL initialisation is needed.
template <class T, std::size_t Cap>
struct Dpdk {
  static_assert(sizeof(T) % 4 == 0);
  static constexpr bool available = true;
  static constexpr const char* name = "dpdk";
  rte_ring* r = nullptr;
  Dpdk() {
    const unsigned slots = unsigned(Cap) * 2;  // RING_F_EXACT_SZ rounds Cap+1 up
    const ssize_t bytes = rte_ring_get_memsize_elem(sizeof(T), slots);
    if (bytes < 0) throw std::runtime_error("rte_ring_get_memsize_elem failed");
    void* mem = std::aligned_alloc(128, (std::size_t(bytes) + 127) & ~std::size_t(127));
    if (!mem) throw std::bad_alloc();
    r = static_cast<rte_ring*>(mem);
    if (rte_ring_init(r, "bench", unsigned(Cap), RING_F_SP_ENQ | RING_F_SC_DEQ | RING_F_EXACT_SZ) != 0)
      throw std::runtime_error("rte_ring_init failed");
  }
  ~Dpdk() { std::free(r); }
  Dpdk(const Dpdk&) = delete;
  Dpdk& operator=(const Dpdk&) = delete;
  // DPDK copies elements through uint32_t/uint64_t pointers. Handing it our
  // struct directly is a strict-aliasing violation that Clang exploits
  // (payloads arrive corrupted), so stage through word buffers; the memcpy
  // calls compile to plain register/vector moves.
  using Words = std::conditional_t<sizeof(T) % 8 == 0, std::uint64_t, std::uint32_t>;
  static constexpr std::size_t kWords = sizeof(T) / sizeof(Words);
  BENCH_ADAPTER_INLINE bool try_push(const T& v) {
    alignas(T) Words buf[kWords];
    std::memcpy(buf, &v, sizeof(T));
    return rte_ring_sp_enqueue_elem(r, buf, sizeof(T)) == 0;
  }
  BENCH_ADAPTER_INLINE bool try_pop(T& v) {
    alignas(T) Words buf[kWords];
    if (rte_ring_sc_dequeue_elem(r, buf, sizeof(T)) != 0) return false;
    std::memcpy(&v, buf, sizeof(T));
    return true;
  }
};
#else
template <class T, std::size_t Cap>
struct Dpdk {
  static constexpr bool available = false;
  static constexpr const char* name = "dpdk";
  bool try_push(const T&) { return false; }
  bool try_pop(T&) { return false; }
};
#endif

// ------------------------------------------------------------ registry ----
template <template <class, std::size_t> class... As>
struct AdapterList {};

// Every queue in the comparison, ours first.
using AllAdapters = AdapterList<SpscrbV0, Rigtorp, Folly, Boost, Moodycamel, AtomicQueueNil,
                                AtomicQueue2, Dpdk>;

// Calls f.template operator()<A<T, Cap>>() for every available adapter.
template <class T, std::size_t Cap, class F, template <class, std::size_t> class... As>
void for_each_adapter(AdapterList<As...>, F&& f) {
  (
      [&] {
        if constexpr (As<T, Cap>::available) f.template operator()<As<T, Cap>>();
      }(),
      ...);
}

}  // namespace bench

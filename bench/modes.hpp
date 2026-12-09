// The three benchmark modes. Each is templated on an adapter (queue type) so
// the queue operations inline into the measurement loops; the loops are
// identical for every queue.
//
// pingpong   : round-trip latency with one message in flight. Thread A pushes
//              into queue 1 and waits for the echo on queue 2; thread B echoes.
//              Measures the cost of handing cache lines back and forth with an
//              otherwise idle system.
// throughput : the producer pushes `count` messages as fast as it can, the
//              consumer pops them. Reports messages per second.
// load       : one-way latency under a paced load. The producer releases a
//              burst of `burst` messages every `burst / rate` seconds and
//              stamps each message with the burst's *scheduled* release time,
//              so a stalled producer still charges the delay to the queue
//              (no "coordinated omission"). The consumer records
//              now - stamp for every message.
//
// Spin loops are pure busy-waits (no pause instruction), as in a typical
// low-latency deployment with dedicated cores.
#pragma once

#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>

#include "histogram.hpp"
#include "messages.hpp"
#include "thread_util.hpp"
#include "tsc.hpp"

namespace bench {

struct Params {
  ThreadOptions threads;
  std::uint64_t count = 10'000'000;  // measured messages / round trips
  std::uint64_t warmup = 0;          // extra un-measured messages first
  double rate = 1e6;                 // load mode: messages per second
  std::uint64_t burst = 1;           // load mode: messages per release
  double tsc_ghz = 0;                // ticks per ns
};

struct Result {
  Histogram hist;                // pingpong: RTT; load: one-way (cycles)
  double msgs_per_sec = 0;       // throughput mode
  std::uint64_t elapsed_cycles = 0;
  std::uint64_t negative = 0;    // load mode: stamps in the future (TSC skew)
  std::uint64_t errors = 0;      // ordering / integrity failures
};

// The queue's memory is first touched on the producer's CPU (matters on
// multi-socket machines), then the calling thread's affinity is restored.
template <class Q>
std::unique_ptr<Q> make_queue(int cpu) {
  cpu_set_t old;
  pthread_getaffinity_np(pthread_self(), sizeof(old), &old);
  pin_current_thread(cpu);
  auto q = std::make_unique<Q>();
  pthread_setaffinity_np(pthread_self(), sizeof(old), &old);
  return q;
}

template <class Q, class T>
Result run_pingpong(const Params& p) {
  using Tr = MsgTraits<T>;
  auto q1 = make_queue<Q>(p.threads.producer_cpu);
  auto q2 = make_queue<Q>(p.threads.consumer_cpu);
  Result r;
  const std::uint64_t total = p.warmup + p.count;

  auto a = [&] {
    T in{};
    for (std::uint64_t i = 1; i <= total; ++i) {
      const T out = Tr::make(i, 0);
      const std::uint64_t t0 = tsc_begin();
      while (!q1->try_push(out)) {
      }
      while (!q2->try_pop(in)) {
      }
      const std::uint64_t t1 = tsc_end();
      if (i > p.warmup) r.hist.record(t1 - t0);
      if (Tr::seq(in) != i || !Tr::intact(in)) r.errors++;
    }
  };
  auto b = [&] {
    T m{};
    for (std::uint64_t i = 1; i <= total; ++i) {
      while (!q1->try_pop(m)) {
      }
      while (!q2->try_push(m)) {
      }
    }
  };
  run_pair(p.threads, a, b);
  return r;
}

template <class Q, class T>
Result run_throughput(const Params& p) {
  using Tr = MsgTraits<T>;
  auto q = make_queue<Q>(p.threads.producer_cpu);
  Result r;
  const std::uint64_t total = p.warmup + p.count;
  std::uint64_t t_start = 0, t_end = 0;
  std::atomic<std::uint64_t> start_shared{0};

  auto prod = [&] {
    for (std::uint64_t i = 1; i <= total; ++i) {
      if (i == p.warmup + 1) start_shared.store(rdtsc(), std::memory_order_relaxed);
      const T m = Tr::make(i, 0);
      while (!q->try_push(m)) {
      }
    }
  };
  auto cons = [&] {
    T m{};
    std::uint64_t errors = 0;
    for (std::uint64_t i = 1; i <= total; ++i) {
      while (!q->try_pop(m)) {
      }
      errors += int(Tr::seq(m) != i) | int(!Tr::intact(m));
    }
    t_end = rdtsc();
    r.errors = errors;
  };
  run_pair(p.threads, prod, cons);
  t_start = start_shared.load();
  r.elapsed_cycles = t_end - t_start;
  r.msgs_per_sec = double(p.count) / (double(r.elapsed_cycles) / (p.tsc_ghz * 1e9));
  return r;
}

template <class Q, class T>
Result run_load(const Params& p) {
  using Tr = MsgTraits<T>;
  if (p.burst == 0 || p.rate <= 0) throw std::invalid_argument("load: burst and rate must be > 0");
  auto q = make_queue<Q>(p.threads.producer_cpu);
  Result r;
  const std::uint64_t bursts_warm = (p.warmup + p.burst - 1) / p.burst;
  const std::uint64_t bursts_meas = (p.count + p.burst - 1) / p.burst;
  const std::uint64_t total = (bursts_warm + bursts_meas) * p.burst;
  const std::uint64_t first_measured = bursts_warm * p.burst + 1;
  const double period = double(p.burst) / p.rate * p.tsc_ghz * 1e9;  // cycles

  auto prod = [&] {
    const std::uint64_t start = rdtsc() + 10'000;
    std::uint64_t seq = 1;
    for (std::uint64_t b = 0; b < bursts_warm + bursts_meas; ++b) {
      const std::uint64_t due = start + std::uint64_t(double(b) * period);
      while (rdtsc() < due) {
      }
      for (std::uint64_t k = 0; k < p.burst; ++k, ++seq) {
        const T m = Tr::make(seq, due);
        while (!q->try_push(m)) {
        }
      }
    }
  };
  auto cons = [&] {
    T m{};
    std::uint64_t prev_tsc = 0, errors = 0, negative = 0;
    for (std::uint64_t i = 1; i <= total; ++i) {
      while (!q->try_pop(m)) {
      }
      const std::uint64_t now = rdtsc();
      const std::uint64_t stamp = Tr::tsc(m);
      if (i >= first_measured) {
        if (now >= stamp)
          r.hist.record(now - stamp);
        else
          negative++;
      }
      // Msg8 carries only the stamp (non-decreasing); Msg64 also the seq.
      if constexpr (sizeof(T) == 8)
        errors += stamp < prev_tsc;
      else
        errors += int(Tr::seq(m) != i) | int(!Tr::intact(m));
      prev_tsc = stamp;
    }
    r.errors = errors;
    r.negative = negative;
  };
  run_pair(p.threads, prod, cons);
  return r;
}

}  // namespace bench

// Correctness stress test for every queue in the comparison.
//
// For each queue x message type x capacity: a producer pushes 1..N and a
// consumer checks that it receives exactly 1..N in order, with every payload
// word intact (catches torn / stale / duplicated / lost messages). Both sides
// insert random delays so many different interleavings are explored, and
// small capacities force constant wrap-around and full/empty transitions.
//
// Our own queue additionally gets exact single-threaded capacity checks.
//
//   spscrb_stress [N]   (default 2,000,000 messages per configuration;
//                        or env SPSCRB_STRESS_N)
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <thread>

#include "adapters.hpp"

using namespace bench;

namespace {

int failures = 0;

void check(bool ok, const std::string& what) {
  if (!ok) {
    std::printf("FAIL: %s\n", what.c_str());
    failures++;
  }
}

// Spins for a random number of iterations roughly once every `one_in` calls.
struct Jitter {
  std::mt19937_64 rng;
  explicit Jitter(std::uint64_t seed) : rng(seed) {}
  void maybe(unsigned one_in) {
    if (rng() % one_in == 0) {
      const unsigned spins = unsigned(rng() % 2000);
      for (unsigned i = 0; i < spins; ++i) asm volatile("" ::: "memory");
    }
  }
};

template <class Q, class T>
void stress(std::uint64_t n, std::size_t cap) {
  using Tr = MsgTraits<T>;
  auto q = std::make_unique<Q>();
  std::uint64_t bad_order = 0, bad_payload = 0, first_bad = 0;

  std::thread prod([&] {
    Jitter j(1234 + cap);
    for (std::uint64_t i = 1; i <= n; ++i) {
      const T m = Tr::make(i, 0);
      while (!q->try_push(m)) {
      }
      j.maybe(4096);
    }
  });
  std::thread cons([&] {
    Jitter j(5678 + cap);
    T m{};
    for (std::uint64_t i = 1; i <= n; ++i) {
      while (!q->try_pop(m)) {
      }
      if (Tr::seq(m) != i) {
        if (!bad_order++) first_bad = i;
      }
      if (!Tr::intact(m)) bad_payload++;
      j.maybe(4096);
    }
  });
  prod.join();
  cons.join();

  T extra{};
  const bool drained = !q->try_pop(extra);
  const std::string id = std::string(Q::name) + " msg=" + Tr::name + " cap=" + std::to_string(cap);
  check(bad_order == 0, id + ": " + std::to_string(bad_order) + " out-of-order (first at " +
                            std::to_string(first_bad) + ")");
  check(bad_payload == 0, id + ": " + std::to_string(bad_payload) + " corrupted payloads");
  check(drained, id + ": queue not empty after consuming everything");
  std::printf("%-14s msg=%-2s cap=%-6zu %s\n", Q::name, Tr::name, cap,
              (bad_order || bad_payload || !drained) ? "FAILED" : "ok");
}

// Exact capacity / FIFO semantics, single-threaded, for our own queue.
template <class T, std::size_t Cap>
void capacity_semantics() {
  using Tr = MsgTraits<T>;
  auto q = std::make_unique<spscrb::Queue<T, Cap>>();
  const std::string id = std::string("spscrb_v0 semantics msg=") + Tr::name + " cap=" + std::to_string(Cap);
  T m{};
  check(!q->try_pop(m), id + ": pop from new queue succeeded");
  for (int round = 0; round < 3; ++round) {  // several rounds to cross wrap-around
    for (std::uint64_t i = 1; i <= Cap; ++i) check(q->try_push(Tr::make(i, 0)), id + ": push below capacity failed");
    check(!q->try_push(Tr::make(Cap + 1, 0)), id + ": push into full queue succeeded");
    for (std::uint64_t i = 1; i <= Cap / 2; ++i) check(q->try_pop(m) && Tr::seq(m) == i, id + ": wrong element");
    for (std::uint64_t i = 1; i <= Cap / 2; ++i) check(q->try_push(Tr::make(Cap + i, 0)), id + ": refill failed");
    check(!q->try_push(Tr::make(1, 0)), id + ": push into full queue succeeded (after wrap)");
    for (std::uint64_t i = Cap / 2 + 1; i <= Cap + Cap / 2; ++i)
      check(q->try_pop(m) && Tr::seq(m) == i && Tr::intact(m), id + ": wrong element after wrap");
    check(!q->try_pop(m), id + ": pop from drained queue succeeded");
  }
}

template <class T, std::size_t Cap>
void stress_all(std::uint64_t n) {
  for_each_adapter<T, Cap>(AllAdapters{}, [&]<class Q>() { stress<Q, T>(n, Cap); });
}

}  // namespace

int main(int argc, char** argv) {
  std::uint64_t n = 2'000'000;
  if (const char* e = std::getenv("SPSCRB_STRESS_N")) n = std::strtoull(e, nullptr, 10);
  if (argc > 1) n = std::strtoull(argv[1], nullptr, 10);

  capacity_semantics<Msg8, 2>();
  capacity_semantics<Msg8, 8>();
  capacity_semantics<Msg64, 4>();
  capacity_semantics<Msg64, 1024>();

  stress_all<Msg8, 4>(n);
  stress_all<Msg8, 1024>(n);
  stress_all<Msg64, 4>(n);
  stress_all<Msg64, 1024>(n);

  if (failures) {
    std::printf("\n%d check(s) failed\n", failures);
    return 1;
  }
  std::printf("\nall checks passed\n");
  return 0;
}

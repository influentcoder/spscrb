// Thread pinning and the two-thread runner used by every benchmark mode.
#pragma once

#include <pthread.h>
#include <sched.h>
#include <sys/mman.h>

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>
#include <thread>

namespace bench {

inline void pin_current_thread(int cpu) {
  cpu_set_t set;
  CPU_ZERO(&set);
  CPU_SET(cpu, &set);
  if (int rc = pthread_setaffinity_np(pthread_self(), sizeof(set), &set); rc != 0) {
    throw std::runtime_error("pthread_setaffinity_np(cpu " + std::to_string(cpu) +
                             "): " + std::strerror(rc));
  }
}

// Optional real-time scheduling (needs CAP_SYS_NICE / root).
inline void set_fifo(int priority) {
  sched_param sp{};
  sp.sched_priority = priority;
  if (int rc = pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp); rc != 0) {
    throw std::runtime_error(std::string("SCHED_FIFO: ") + std::strerror(rc));
  }
}

inline void lock_memory() {
  if (mlockall(MCL_CURRENT | MCL_FUTURE) != 0) {
    throw std::runtime_error(std::string("mlockall: ") + std::strerror(errno));
  }
}

struct ThreadOptions {
  int producer_cpu = 0;
  int consumer_cpu = 1;
  int fifo_priority = 0;  // 0 = leave the default scheduler
};

// Runs `producer` and `consumer` on their own pinned threads. Both start
// spinning at a barrier, so neither begins its timed section before the other
// thread is running and pinned.
template <class P, class C>
void run_pair(const ThreadOptions& opt, P&& producer, C&& consumer) {
  std::atomic<int> ready{0};
  std::atomic<bool> go{false};
  std::atomic<bool> abort{false};
  std::exception_ptr err_p, err_c;

  auto wrap = [&](int cpu, auto& body, std::exception_ptr& err) {
    try {
      pin_current_thread(cpu);
      if (opt.fifo_priority > 0) set_fifo(opt.fifo_priority);
    } catch (...) {
      err = std::current_exception();
    }
    ready.fetch_add(1);
    while (!go.load(std::memory_order_acquire)) {
    }
    if (!err && !abort.load()) body();
  };

  std::thread tc([&] { wrap(opt.consumer_cpu, consumer, err_c); });
  std::thread tp([&] { wrap(opt.producer_cpu, producer, err_p); });
  while (ready.load() != 2) {
  }
  // If either thread failed to set up, the other must not wait forever for it.
  if (err_p || err_c) {
    abort.store(true);
    go.store(true, std::memory_order_release);
    tc.join();
    tp.join();
    std::rethrow_exception(err_p ? err_p : err_c);
  }
  go.store(true, std::memory_order_release);
  tp.join();
  tc.join();
}

}  // namespace bench

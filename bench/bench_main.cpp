// spscrb_bench: runs ONE configuration (queue x message size x capacity x
// mode) and prints one JSON line. tools/run_bench.py drives the full matrix,
// with repetitions in fresh processes.
//
//   spscrb_bench --list
//   spscrb_bench --calibrate          (prints TSC GHz)
//   spscrb_bench --queue rigtorp --msg 64 --cap 1024 --mode pingpong
//                --cpus 2,3 [--count N] [--warmup N] [--rate R] [--burst B]
//                [--fifo PRIO] [--mlock] [--tsc-ghz G]
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

#include "adapters.hpp"
#include "modes.hpp"

#ifndef SPSCRB_CAPS
#define SPSCRB_CAPS 1024, 65536
#endif
#ifndef SPSCRB_COMPILER
#define SPSCRB_COMPILER "unknown"
#endif
#ifndef SPSCRB_FLAGS
#define SPSCRB_FLAGS "unknown"
#endif

namespace {

using namespace bench;

using RunFn = Result (*)(const Params&);
struct Entry {
  std::string queue;
  std::string msg;
  std::size_t cap;
  RunFn pingpong, throughput, load;
};

template <std::size_t... Caps>
struct CapList {};

template <class T, std::size_t Cap>
void register_cap(std::vector<Entry>& out) {
  for_each_adapter<T, Cap>(AllAdapters{}, [&]<class Q>() {
    out.push_back(Entry{Q::name, MsgTraits<T>::name, Cap, &run_pingpong<Q, T>,
                        &run_throughput<Q, T>, &run_load<Q, T>});
  });
}

template <class T, std::size_t... Caps>
void register_msg(std::vector<Entry>& out, CapList<Caps...>) {
  (register_cap<T, Caps>(out), ...);
}

std::vector<Entry> registry() {
  std::vector<Entry> out;
  register_msg<Msg8>(out, CapList<SPSCRB_CAPS>{});
  register_msg<Msg64>(out, CapList<SPSCRB_CAPS>{});
  return out;
}

[[noreturn]] void usage(const char* why) {
  std::fprintf(stderr,
               "error: %s\n"
               "usage: spscrb_bench --list | --calibrate\n"
               "       spscrb_bench --queue Q --msg 8|64 --cap N --mode pingpong|throughput|load\n"
               "                    --cpus P,C [--count N] [--warmup N] [--rate MSGS_PER_S]\n"
               "                    [--burst B] [--fifo PRIO] [--mlock] [--tsc-ghz G]\n",
               why);
  std::exit(2);
}

void print_stats(const Histogram& h, double ghz) {
  auto ns = [&](double cyc) { return cyc / ghz; };
  std::printf(
      "\"count\":%llu,\"min_ns\":%.2f,\"mean_ns\":%.2f,\"p50_ns\":%.2f,\"p90_ns\":%.2f,"
      "\"p99_ns\":%.2f,\"p999_ns\":%.2f,\"p9999_ns\":%.2f,\"max_ns\":%.2f",
      (unsigned long long)h.count(), ns(double(h.min())), ns(h.mean()), ns(h.quantile(0.5)),
      ns(h.quantile(0.9)), ns(h.quantile(0.99)), ns(h.quantile(0.999)),
      ns(h.quantile(0.9999)), ns(double(h.max())));
}

}  // namespace

int main(int argc, char** argv) {
  std::map<std::string, std::string> args;
  bool list = false, mlock = false, calibrate = false;
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    if (a == "--list") {
      list = true;
    } else if (a == "--calibrate") {
      calibrate = true;
    } else if (a == "--mlock") {
      mlock = true;
    } else if (a.rfind("--", 0) == 0 && i + 1 < argc) {
      args[a.substr(2)] = argv[++i];
    } else {
      usage(("bad argument: " + a).c_str());
    }
  }

  if (calibrate) {  // one long calibration, reused by the runner via --tsc-ghz
    std::printf("%.6f\n", calibrate_tsc_ghz(1'000'000'000));
    return 0;
  }
  const auto entries = registry();
  if (list) {
    for (const auto& e : entries) std::printf("%s %s %zu\n", e.queue.c_str(), e.msg.c_str(), e.cap);
    return 0;
  }

  auto get = [&](const char* k) -> std::string {
    auto it = args.find(k);
    if (it == args.end()) usage((std::string("missing --") + k).c_str());
    return it->second;
  };
  auto get_or = [&](const char* k, const std::string& d) {
    auto it = args.find(k);
    return it == args.end() ? d : it->second;
  };

  const std::string queue = get("queue"), msg = get("msg"), mode = get("mode");
  const std::size_t cap = std::stoull(get("cap"));
  const Entry* entry = nullptr;
  for (const auto& e : entries)
    if (e.queue == queue && e.msg == msg && e.cap == cap) entry = &e;
  if (!entry) usage("unknown queue/msg/cap combination (see --list)");

  Params p;
  const std::string cpus = get("cpus");
  const auto comma = cpus.find(',');
  if (comma == std::string::npos) usage("--cpus must be PRODUCER,CONSUMER");
  p.threads.producer_cpu = std::stoi(cpus.substr(0, comma));
  p.threads.consumer_cpu = std::stoi(cpus.substr(comma + 1));
  p.threads.fifo_priority = std::stoi(get_or("fifo", "0"));
  p.rate = std::stod(get_or("rate", "1000000"));
  p.burst = std::stoull(get_or("burst", "1"));
  const std::uint64_t default_count = mode == "throughput" ? 100'000'000 : mode == "load" ? 5'000'000 : 2'000'000;
  p.count = std::stoull(get_or("count", std::to_string(default_count)));
  // Enough warm-up to cycle through every slot (page faults, cache warming).
  p.warmup = std::stoull(get_or("warmup", std::to_string(std::max<std::uint64_t>(100'000, 4 * cap))));
  p.tsc_ghz = std::stod(get_or("tsc-ghz", "0"));
  if (p.tsc_ghz <= 0) p.tsc_ghz = calibrate_tsc_ghz();

  Result r;
  try {
    if (mlock) lock_memory();
    if (mode == "pingpong") r = entry->pingpong(p);
    else if (mode == "throughput") r = entry->throughput(p);
    else if (mode == "load") r = entry->load(p);
    else usage("unknown --mode");
  } catch (const std::exception& ex) {
    std::fprintf(stderr, "error: %s\n", ex.what());
    return 1;
  }

  std::printf("{\"queue\":\"%s\",\"msg\":%s,\"cap\":%zu,\"mode\":\"%s\",\"producer_cpu\":%d,"
              "\"consumer_cpu\":%d,\"count\":%llu,\"warmup\":%llu,\"tsc_ghz\":%.6f,"
              "\"compiler\":\"%s\",\"flags\":\"%s\",\"errors\":%llu",
              queue.c_str(), msg.c_str(), cap, mode.c_str(), p.threads.producer_cpu,
              p.threads.consumer_cpu, (unsigned long long)p.count, (unsigned long long)p.warmup,
              p.tsc_ghz, SPSCRB_COMPILER, SPSCRB_FLAGS, (unsigned long long)r.errors);
  if (mode == "throughput") {
    std::printf(",\"msgs_per_sec\":%.0f,\"ns_per_msg\":%.3f", r.msgs_per_sec, 1e9 / r.msgs_per_sec);
  } else {
    if (mode == "load")
      std::printf(",\"rate\":%.0f,\"burst\":%llu,\"negative\":%llu", p.rate,
                  (unsigned long long)p.burst, (unsigned long long)r.negative);
    std::printf(",\"lat\":{");
    print_stats(r.hist, p.tsc_ghz);
    std::printf("}");
  }
  std::printf("}\n");
  return r.errors ? 3 : 0;
}

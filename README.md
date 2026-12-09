# spscrb: a fast single-producer / single-consumer ring buffer

Goal: the lowest-latency SPSC queue we can build for x86-64, measured against
the queues the industry already uses. The target workload is trading and
exchange infrastructure.

## Decisions so far

| topic | decision |
|---|---|
| Primary score | Latency percentiles (p50 to p99.99, max), measured idle (round trip) and under paced, bursty load |
| Secondary score | Maximum throughput |
| Payload | Fixed-size, trivially copyable elements. Benchmarked at 8 B and 64 B (one cache line) |
| API | Non-blocking `try_push` / `try_pop`; the caller decides how to wait. Zero-copy claim/commit planned |
| Capacity | Compile-time power of two |
| Language | Header-only C++20 in a restrained style (no exceptions, virtuals or hot-path allocation); generated assembly is checked |
| Compilers | GCC and Clang, both benchmarked |
| Hardware | Development on a laptop (Intel hybrid, native Linux). Reported numbers from rented bare metal, Intel and AMD |

## Baselines

All are vendored or detected at build time; see `third_party/VERSIONS`.

| name | library | design notes |
|---|---|---|
| `rigtorp` | rigtorp/SPSCQueue v2.0.1 | Cached indices, padded slots; the usual reference |
| `folly` | folly `ProducerConsumerQueue` (v2026.12.07) | Cached indices, one cache line per side |
| `boost` | `boost::lockfree::spsc_queue` (system Boost) | Compile-time capacity, no index caching |
| `moodycamel` | cameron314/readerwriterqueue v1.0.7 | Linked ring blocks |
| `atomic_queue` / `atomic_queue2` | max0x7ba/atomic_queue v1.9.4 (SPSC mode) | Per-slot sentinel / state; no shared index reads |
| `dpdk` | DPDK `rte_ring`, SP/SC mode (system libdpdk) | Head/tail pairs; no index caching |
| `spscrb_v0` | **ours**, `include/spscrb/queue.hpp` | The classic cached-index design: our starting point |

## Layout

```
include/spscrb/queue.hpp   the library (header-only)
bench/                     benchmark harness: adapters, modes, histogram, TSC timing
tests/stress.cpp           multi-threaded correctness stress test (all queues)
tools/run_bench.py         runs the matrix in fresh processes, writes results/ + summary
tools/tune.sh              shows / applies CPU settings for stable numbers
tools/asm.sh               prints each queue's push/pop machine code
third_party/               vendored baseline headers (+ fetch.sh to refresh them)
docs/BENCHMARKING.md       methodology and machine setup (laptop and servers)
```

## Build and test

```bash
# Debian / Ubuntu
sudo apt install build-essential clang cmake ninja-build pkg-config libboost-dev libdpdk-dev

cmake -S . -B build-gcc -G Ninja -DCMAKE_CXX_COMPILER=g++
ninja -C build-gcc
build-gcc/spscrb_stress                 # every queue, 8 B and 64 B, small and large capacity

# ThreadSanitizer build
cmake -S . -B build-tsan -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DSPSCRB_SANITIZE=thread
ninja -C build-tsan && (cd build-tsan && ctest --output-on-failure)
```

Boost and DPDK are optional. Without them those two baselines are skipped.

## Benchmark

```bash
tools/tune.sh status                                     # check the machine
tools/run_bench.py --build build-gcc --quick             # smoke run, ~1 min
tools/run_bench.py --build build-gcc --build build-clang # full matrix, 5 runs each
tools/asm.sh build-gcc push8                             # compare generated code
```

See [docs/BENCHMARKING.md](docs/BENCHMARKING.md) before trusting any number.

## Status and next steps

1. **Done: infrastructure.** Harness, baselines, stress test, TSan, assembly
   probes, runner, and v0 (the classic design).
2. **Next: first laptop baseline.** Measure v0 against the baselines on a tuned laptop.
3. **Then: design candidates,** each kept only if it wins on the numbers:
   - Per-slot sequence or valid flags, so the consumer never reads the
     producer's index. This saves one cache-line transfer per message.
   - Batched index publication and batched pop APIs (helps throughput, may hurt latency)
   - Zero-copy `claim`/`commit` so messages are built directly in the slot
   - Cache-line demotion (`cldemote`) and prefetch hints for the slot the
     consumer will read next
   - Layout variations: slot padding, index placement, huge pages

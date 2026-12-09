# Benchmarking methodology and machine setup

## What we measure

The primary score is **latency percentiles**. Maximum throughput is the
secondary score. Three modes (see `bench/modes.hpp`):

| mode | what it measures | why it matters |
|---|---|---|
| `pingpong` | Round trip with one message in flight: A → queue 1 → B → queue 2 → A. Reported as a full round trip (two one-way hops). | The minimum cost of handing a message to another core on an idle system. |
| `load` | One-way latency while the producer sends paced bursts (`RATExBURST`, e.g. `1Mx32` = 1M msg/s, sent in bursts of 32). Every message is stamped with its burst's **scheduled** send time. | Realistic market-data style load. Because the stamp is the scheduled time, a producer stalled on a full queue is still charged for the delay. This avoids "coordinated omission", which hides exactly the stalls we care about. |
| `throughput` | Messages per second with the producer pushing flat out. | The ceiling: how big a burst the consumer can absorb before a backlog builds. |

Message sizes: **8 B** (like-for-like with how other libraries publish their
numbers) and **64 B** (one cache line, a realistic message).

### Rules that keep the comparison fair

- Every queue runs through the same inlined loops with the same compiler and
  flags. Adapters (`bench/adapters.hpp`) only translate API names.
- Spin loops are pure busy-waits with no `pause` instruction, the usual
  deployment with dedicated cores.
- Warm-up passes through every slot at least 4 times before measuring, which
  handles page faults and cache warming.
- Each run is a **fresh process**. The order of configurations is shuffled in
  every round, and summaries report the **median over runs**.
- Every result records the machine configuration (`sysinfo.json`): CPU,
  microcode, kernel command line, governor, turbo, SMT, isolation, compiler,
  flags and git commit.
- Timing uses `rdtsc`. This assumes an invariant TSC that is synchronised
  across cores, which `run_bench.py` checks. One-way stamps that appear to be
  in the future (TSC skew) are counted as `negative` rather than silently
  dropped.
- Correctness is checked during every benchmark (sequence and payload).
  A run with errors is flagged in the summary.

### Known caveats

- The DPDK adapter has to pass data through word buffers (strict aliasing; see
  the adapter comment). This adds a few register moves for 64 B messages.
- moodycamel's `ReaderWriterQueue` is unbounded by design. The benchmark uses
  `try_enqueue`, which never allocates, so it behaves as a bounded queue.
- `atomic_queue` (the zero-sentinel variant) only supports 8-byte messages.

## Running

```bash
# Build with both compilers (the compiler is a variable we measure).
cmake -S . -B build-gcc   -G Ninja -DCMAKE_CXX_COMPILER=g++
cmake -S . -B build-clang -G Ninja -DCMAKE_CXX_COMPILER=clang++
ninja -C build-gcc && ninja -C build-clang

tools/tune.sh status                      # check the machine first
tools/run_bench.py --build build-gcc --quick                     # ~1 minute smoke run
tools/run_bench.py --build build-gcc --build build-clang --runs 5   # full matrix
```

Results land in `results/<timestamp>-<cpu>/summary.md`. CPUs are chosen
automatically: two different physical P-cores that share an L3, never CPU 0,
and isolated CPUs if there are any. Use `--cpus P,C` to override.

## Machine setup

### Laptop (Intel hybrid, e.g. Legion 5i Pro on Debian)

1. **Use P-cores only.** `tools/tune.sh status` lists the E-cores (on hybrid
   CPUs: `/sys/devices/cpu_atom/cpus`). Never put the producer and consumer on
   two hyperthreads of the same core: they share L1 and make every queue look
   unrealistically fast. The runner warns if you do.
2. **Plugged in, in the performance power profile**
   (`powerprofilesctl set performance`, or the laptop's own performance-mode
   key if it works under Linux), with nothing else running.
3. **Fixed frequency:** `sudo tools/tune.sh apply` sets the performance
   governor and turns turbo off. `sudo tools/tune.sh restore` undoes it.
   Turbo off means lower absolute numbers but much smaller run-to-run variation.
   That variation matters more while comparing designs.
4. **Optional, needs a reboot:** reserve two P-cores for the benchmark by adding
   these to the kernel command line (`/etc/default/grub`, `GRUB_CMDLINE_LINUX`,
   then `sudo update-grub`):

   ```
   isolcpus=nohz,domain,managed_irq,4,6 nohz_full=4,6 rcu_nocbs=4,6 irqaffinity=0-1
   ```

   Replace `4,6` with two P-core CPU numbers on different physical cores.
   Check with `lscpu -e`: different `CORE` values. Then run with `--cpus 4,6`,
   or let the runner pick isolated CPUs automatically.

### Rented bare-metal servers

Requirements: real bare metal (no hypervisor), root access, control of the
kernel command line, working `perf`, and a single socket (or pin to one).

1. Install: `apt install build-essential clang cmake ninja-build pkg-config libboost-dev libdpdk-dev linux-perf`
2. Kernel command line: the isolation options above, plus
   `intel_idle.max_cstate=0 processor.max_cstate=1` (Intel) or
   `processor.max_cstate=1` (AMD) to stop cores from entering deep sleep
   between messages. Turn SMT off: `sudo tools/tune.sh apply --no-smt`.
3. **AMD EPYC/Ryzen:** cores are grouped into CCDs, each with its own L3.
   Run once with both threads in **one** CCD (the default pick) and once
   across CCDs (`--cpus` with CPUs from different `l3_shared_with` groups in
   `sysinfo.json`). These are very different numbers, and production
   deployments use the former.
4. Run the full matrix with both compilers and at least `--runs 7`. Keep the
   whole `results/...` directory: the numbers are only meaningful with their
   `sysinfo.json`.

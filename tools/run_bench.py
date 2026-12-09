#!/usr/bin/env python3
"""Runs the benchmark matrix and summarises it.

Every configuration (build x queue x message size x capacity x scenario) is
run `--runs` times, each in a fresh process, with the order shuffled in every
round so slow drift (temperature, background activity) spreads evenly over
all queues. Results go to results/<timestamp>-<cpu>/:

  sysinfo.json   machine configuration + warnings about it
  results.jsonl  one JSON object per run
  summary.md     median-of-runs tables, best first

Examples:
  tools/run_bench.py --build build-gcc                    # full default matrix
  tools/run_bench.py --build build-gcc --build build-clang --runs 7
  tools/run_bench.py --build build-gcc --quick            # short smoke run
  tools/run_bench.py --summarize results/20261209-...     # redo the summary
"""

import argparse
import datetime
import json
import os
import random
import re
import statistics
import subprocess
import sys
from collections import defaultdict
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

# Load scenarios: (name, messages per second, burst size).
DEFAULT_LOAD = ["1Mx1", "1Mx32", "10Mx1"]


def parse_load(spec):
    """'1Mx32' -> ('1Mx32', 1e6, 32)."""
    m = re.fullmatch(r"([\d.]+)([kKmMgG]?)x(\d+)", spec)
    if not m:
        raise SystemExit(f"bad load scenario {spec!r} (expected e.g. 1Mx32)")
    mult = {"": 1, "k": 1e3, "m": 1e6, "g": 1e9}[m.group(2).lower()]
    return spec, float(m.group(1)) * mult, int(m.group(3))


# ----------------------------------------------------------- system info ----

def read(path, default=None):
    try:
        return Path(path).read_text().strip()
    except OSError:
        return default


def parse_cpulist(s):
    out = set()
    for part in (s or "").split(","):
        part = part.strip()
        if not part:
            continue
        if "-" in part:
            a, b = part.split("-")
            out.update(range(int(a), int(b) + 1))
        else:
            out.add(int(part))
    return out


def cmd(args):
    try:
        return subprocess.run(args, capture_output=True, text=True, timeout=10).stdout.strip()
    except (OSError, subprocess.SubprocessError):
        return None


def cpu_info(cpu):
    base = f"/sys/devices/system/cpu/cpu{cpu}"
    return {
        "core_id": read(f"{base}/topology/core_id"),
        "package": read(f"{base}/topology/physical_package_id"),
        "siblings": read(f"{base}/topology/thread_siblings_list"),
        "l3_shared_with": read(f"{base}/cache/index3/shared_cpu_list"),
        "governor": read(f"{base}/cpufreq/scaling_governor"),
        "driver": read(f"{base}/cpufreq/scaling_driver"),
        "min_khz": read(f"{base}/cpufreq/scaling_min_freq"),
        "max_khz": read(f"{base}/cpufreq/scaling_max_freq"),
    }


def online_cpus():
    return parse_cpulist(read("/sys/devices/system/cpu/online", "0"))


def efficiency_cpus():
    """CPUs that are E-cores on Intel hybrid parts (empty elsewhere)."""
    return parse_cpulist(read("/sys/devices/cpu_atom/cpus", ""))


def pick_cpus():
    """Two CPUs on different physical cores, P-cores only, avoiding CPU 0,
    preferring isolated CPUs and a pair that shares an L3 cache."""
    isolated = parse_cpulist(read("/sys/devices/system/cpu/isolated", ""))
    cands = sorted((isolated or online_cpus()) - efficiency_cpus() - {0})
    first_thread = {}
    for c in cands:
        key = (read(f"/sys/devices/system/cpu/cpu{c}/topology/physical_package_id"),
               read(f"/sys/devices/system/cpu/cpu{c}/topology/core_id"))
        first_thread.setdefault(key, c)
    cores = sorted(first_thread.values())
    for a in cores:
        for b in cores:
            if b > a and b in parse_cpulist(cpu_info(a)["l3_shared_with"]):
                return a, b
    if len(cores) >= 2:
        return cores[0], cores[1]
    raise SystemExit("could not find two separate physical cores; pass --cpus")


def model_name():
    for line in (read("/proc/cpuinfo", "") or "").splitlines():
        if line.startswith("model name"):
            return line.split(":", 1)[1].strip()
    return "unknown"


def collect_sysinfo(cpus):
    flags = ""
    microcode = None
    for line in (read("/proc/cpuinfo", "") or "").splitlines():
        if line.startswith("flags") and not flags:
            flags = line
        if line.startswith("microcode") and microcode is None:
            microcode = line.split(":", 1)[1].strip()
    info = {
        "timestamp": datetime.datetime.now().isoformat(timespec="seconds"),
        "cpu_model": model_name(),
        "microcode": microcode,
        "kernel": os.uname().release,
        "cmdline": read("/proc/cmdline"),
        "virtualization": cmd(["systemd-detect-virt"]) or ("hypervisor flag" if " hypervisor" in flags else "none"),
        "invariant_tsc": " constant_tsc" in flags and " nonstop_tsc" in flags,
        "smt_control": read("/sys/devices/system/cpu/smt/control"),
        "intel_no_turbo": read("/sys/devices/system/cpu/intel_pstate/no_turbo"),
        "cpufreq_boost": read("/sys/devices/system/cpu/cpufreq/boost"),
        "isolated": read("/sys/devices/system/cpu/isolated"),
        "nohz_full": read("/sys/devices/system/cpu/nohz_full"),
        "thp": read("/sys/kernel/mm/transparent_hugepage/enabled"),
        "efficiency_cpus": read("/sys/devices/cpu_atom/cpus"),
        "producer_cpu": cpus[0],
        "consumer_cpu": cpus[1],
        "cpus": {str(c): cpu_info(c) for c in cpus},
        "lscpu": cmd(["lscpu"]),
        "git_commit": cmd(["git", "-C", str(ROOT), "rev-parse", "HEAD"]),
        "git_dirty": bool(cmd(["git", "-C", str(ROOT), "status", "--porcelain", "--untracked-files=no"])),
    }
    info["warnings"] = sysinfo_warnings(info, cpus)
    return info


def sysinfo_warnings(info, cpus):
    w = []
    p, c = (info["cpus"][str(x)] for x in cpus)
    if info["virtualization"] not in ("none", None, ""):
        w.append(f"running under virtualization ({info['virtualization']}): numbers are indicative only")
    if not info["invariant_tsc"]:
        w.append("no invariant TSC: timings are unreliable")
    if cpus[1] in parse_cpulist(p["siblings"]) :
        w.append("producer and consumer are hyperthreads of the SAME core (shared L1): not a fair setup")
    if p["package"] != c["package"]:
        w.append("producer and consumer are on different sockets")
    elif p["l3_shared_with"] and cpus[1] not in parse_cpulist(p["l3_shared_with"]):
        w.append("producer and consumer do not share an L3 (different CCD/CCX on AMD)")
    eff = parse_cpulist(info["efficiency_cpus"] or "")
    for x in cpus:
        if x in eff:
            w.append(f"CPU {x} is an E-core (hybrid CPU): use P-cores")
    for x in cpus:
        g = info["cpus"][str(x)]["governor"]
        if g and g != "performance":
            w.append(f"CPU {x} governor is '{g}', not 'performance' (see tools/tune.sh)")
    if info["intel_no_turbo"] == "0" or info["cpufreq_boost"] == "1":
        w.append("turbo boost is on: run-to-run variation will be higher (see tools/tune.sh)")
    iso = parse_cpulist(info["isolated"] or "")
    if not all(x in iso for x in cpus):
        w.append("benchmark CPUs are not isolated (isolcpus/nohz_full): expect more tail noise")
    return w


# ------------------------------------------------------------------ runs ----

def bench_list(build):
    out = subprocess.run([str(Path(build) / "spscrb_bench"), "--list"], capture_output=True,
                         text=True, check=True).stdout
    return [tuple(line.split()) for line in out.splitlines() if line.strip()]


def run_one(build, cfg, cpus, tsc_ghz, args):
    queue, msg, cap, mode, scen = cfg
    cmdline = [str(Path(build) / "spscrb_bench"), "--queue", queue, "--msg", msg, "--cap", cap,
               "--mode", mode, "--cpus", f"{cpus[0]},{cpus[1]}", "--tsc-ghz", f"{tsc_ghz:.6f}"]
    if scen:
        _, rate, burst = parse_load(scen)
        cmdline += ["--rate", str(rate), "--burst", str(burst)]
    count = {"pingpong": 2_000_000, "throughput": 100_000_000, "load": 5_000_000}[mode]
    if mode == "load" and scen:
        # Keep every load scenario around 2-5 seconds.
        count = int(min(max(parse_load(scen)[1] * 3, 1_000_000), 20_000_000))
    count = max(1000, int(count * args.scale))
    cmdline += ["--count", str(count)]
    if args.fifo:
        cmdline += ["--fifo", str(args.fifo)]
    if args.mlock:
        cmdline += ["--mlock"]
    proc = subprocess.run(cmdline, capture_output=True, text=True)
    if proc.returncode not in (0, 3) or not proc.stdout.strip():
        print(f"  FAILED ({proc.returncode}): {' '.join(cmdline)}\n  {proc.stderr.strip()}", file=sys.stderr)
        return None
    res = json.loads(proc.stdout.strip().splitlines()[-1])
    res["build"] = Path(build).name
    res["scenario"] = scen or mode
    if res.get("errors"):
        print(f"  CORRECTNESS ERRORS in {queue} msg={msg} cap={cap} {mode}: {res['errors']}", file=sys.stderr)
    return res


# --------------------------------------------------------------- summary ----

def summarize(outdir):
    outdir = Path(outdir)
    rows = [json.loads(l) for l in (outdir / "results.jsonl").read_text().splitlines() if l.strip()]
    sysinfo = json.loads((outdir / "sysinfo.json").read_text())
    groups = defaultdict(list)
    for r in rows:
        groups[(r["build"], r["mode"], r["scenario"], r["msg"], r["cap"], r["queue"])].append(r)

    tables = defaultdict(list)
    for (build, mode, scen, msg, cap, queue), rs in groups.items():
        med = lambda f: statistics.median(f(r) for r in rs)
        if mode == "throughput":
            vals = [r["msgs_per_sec"] / 1e6 for r in rs]
            row = {"queue": queue, "key": -statistics.median(vals),
                   "cells": [f"{statistics.median(vals):.1f}", f"{min(vals):.1f}", f"{max(vals):.1f}",
                             f"{med(lambda r: r['ns_per_msg']):.2f}"]}
        else:
            lat = lambda k: med(lambda r: r["lat"][k])
            row = {"queue": queue, "key": lat("p50_ns") + lat("p99_ns"),
                   "cells": [f"{lat('p50_ns'):.0f}", f"{lat('p90_ns'):.0f}", f"{lat('p99_ns'):.0f}",
                             f"{lat('p999_ns'):.0f}", f"{lat('p9999_ns'):.0f}", f"{lat('max_ns'):.0f}"]}
        row["runs"] = len(rs)
        row["errors"] = sum(r.get("errors", 0) for r in rs)
        tables[(mode, scen, msg, cap, build)].append(row)

    lines = [f"# Benchmark summary: {sysinfo['cpu_model']}", "",
             f"- When: {sysinfo['timestamp']}, git {str(sysinfo.get('git_commit'))[:10]}"
             f"{' (dirty)' if sysinfo.get('git_dirty') else ''}",
             f"- CPUs: producer {sysinfo['producer_cpu']}, consumer {sysinfo['consumer_cpu']}; "
             f"kernel {sysinfo['kernel']}; virtualization: {sysinfo['virtualization']}",
             "- Every cell is the median over runs (separate processes). Latencies in ns.",
             "- pingpong = round trip (two one-way hops). load = one-way, stamped at the scheduled send time.",
             ""]
    if sysinfo.get("warnings"):
        lines += ["**Warnings about this machine setup:**", ""] + [f"- {w}" for w in sysinfo["warnings"]] + [""]
    order = {"pingpong": 0, "load": 1, "throughput": 2}
    for key in sorted(tables, key=lambda k: (order[k[0]], k[1], int(k[2]), int(k[3]), k[4])):
        mode, scen, msg, cap, build = key
        title = {"pingpong": "Round-trip latency (idle)", "throughput": "Throughput",
                 "load": f"One-way latency under load ({scen}: rate x burst)"}[mode]
        lines.append(f"## {title} | msg {msg} B | cap {cap} | {build}")
        lines.append("")
        if mode == "throughput":
            lines.append("| queue | Mmsg/s (median) | min | max | ns/msg | runs |")
            lines.append("|---|---:|---:|---:|---:|---:|")
        else:
            lines.append("| queue | p50 | p90 | p99 | p99.9 | p99.99 | max | runs |")
            lines.append("|---|---:|---:|---:|---:|---:|---:|---:|")
        for row in sorted(tables[key], key=lambda r: r["key"]):
            flag = " **ERRORS**" if row["errors"] else ""
            lines.append(f"| {row['queue']}{flag} | " + " | ".join(row["cells"]) + f" | {row['runs']} |")
        lines.append("")
    (outdir / "summary.md").write_text("\n".join(lines))
    return outdir / "summary.md"


# ------------------------------------------------------------------ main ----

def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--build", action="append", help="build directory (repeatable, e.g. one per compiler)")
    ap.add_argument("--cpus", help="PRODUCER,CONSUMER (default: picked automatically)")
    ap.add_argument("--queues", default="all", help="comma-separated queue names or 'all'")
    ap.add_argument("--msgs", default="8,64")
    ap.add_argument("--caps", default="all", help="comma-separated capacities or 'all' compiled ones")
    ap.add_argument("--modes", default="pingpong,load,throughput")
    ap.add_argument("--load", default=",".join(DEFAULT_LOAD), help="load scenarios RATExBURST, e.g. 1Mx1,1Mx32")
    ap.add_argument("--runs", type=int, default=5)
    ap.add_argument("--scale", type=float, default=1.0, help="multiply message counts (e.g. 0.1)")
    ap.add_argument("--quick", action="store_true", help="--runs 1 --scale 0.05")
    ap.add_argument("--fifo", type=int, default=0, help="SCHED_FIFO priority (needs root)")
    ap.add_argument("--mlock", action="store_true")
    ap.add_argument("--out", default=str(ROOT / "results"))
    ap.add_argument("--summarize", metavar="DIR", help="only (re)build summary.md for DIR")
    args = ap.parse_args()

    if args.summarize:
        print(summarize(args.summarize))
        return
    if not args.build:
        ap.error("--build is required")
    if args.quick:
        args.runs, args.scale = 1, 0.05

    cpus = tuple(int(x) for x in args.cpus.split(",")) if args.cpus else pick_cpus()
    info = collect_sysinfo(cpus)
    for w in info["warnings"]:
        print(f"warning: {w}", file=sys.stderr)

    builds = [str(Path(b).resolve()) for b in args.build]
    tsc_ghz = float(subprocess.run([str(Path(builds[0]) / "spscrb_bench"), "--calibrate"],
                                   capture_output=True, text=True, check=True).stdout)
    info["tsc_ghz"] = tsc_ghz

    modes = args.modes.split(",")
    scenarios = [parse_load(s)[0] for s in args.load.split(",")] if "load" in modes else []
    configs = []
    for b in builds:
        for queue, msg, cap in bench_list(b):
            if args.queues != "all" and queue not in args.queues.split(","):
                continue
            if msg not in args.msgs.split(","):
                continue
            if args.caps != "all" and cap not in args.caps.split(","):
                continue
            for mode in modes:
                for scen in (scenarios if mode == "load" else [None]):
                    configs.append((b, (queue, msg, cap, mode, scen)))

    slug = re.sub(r"[^A-Za-z0-9]+", "-", info["cpu_model"]).strip("-")[:40]
    outdir = Path(args.out) / f"{datetime.datetime.now():%Y%m%d-%H%M%S}-{slug}"
    outdir.mkdir(parents=True)
    (outdir / "sysinfo.json").write_text(json.dumps(info, indent=2))
    print(f"{len(configs)} configurations x {args.runs} runs on CPUs {cpus[0]},{cpus[1]} -> {outdir}")

    with open(outdir / "results.jsonl", "w") as f:
        done, total = 0, len(configs) * args.runs
        for rnd in range(args.runs):
            order = configs[:]
            random.Random(rnd).shuffle(order)
            for build, cfg in order:
                done += 1
                print(f"[{done}/{total}] round {rnd + 1}: {Path(build).name} {' '.join(c for c in cfg if c)}",
                      flush=True)
                res = run_one(build, cfg, cpus, tsc_ghz, args)
                if res:
                    res["round"] = rnd
                    f.write(json.dumps(res) + "\n")
                    f.flush()
    print(f"summary: {summarize(outdir)}")


if __name__ == "__main__":
    main()

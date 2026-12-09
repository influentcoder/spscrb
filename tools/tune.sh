#!/usr/bin/env bash
# Shows or changes the CPU settings that matter for stable benchmark numbers.
#
#   tools/tune.sh status            # read-only, no root needed
#   sudo tools/tune.sh apply [--no-smt]
#                                   # performance governor, turbo off,
#                                   # optionally hyperthreading off
#   sudo tools/tune.sh restore      # undo what 'apply' changed
#
# Settings that need a reboot (isolcpus, nohz_full, ...) are described in
# docs/BENCHMARKING.md; this script does not touch the kernel command line.
set -euo pipefail

STATE=/var/tmp/spscrb-tune.state
SYS=/sys/devices/system/cpu

turbo_file() {
  if [[ -f $SYS/intel_pstate/no_turbo ]]; then echo "$SYS/intel_pstate/no_turbo"
  elif [[ -f $SYS/cpufreq/boost ]]; then echo "$SYS/cpufreq/boost"
  fi
}

status() {
  echo "CPU:        $(grep -m1 'model name' /proc/cpuinfo | cut -d: -f2- | sed 's/^ //')"
  echo "governors:  $(cat $SYS/cpu*/cpufreq/scaling_governor 2>/dev/null | sort | uniq -c | tr -s ' ' | paste -sd, -)"
  local tf; tf=$(turbo_file || true)
  if [[ -n ${tf:-} ]]; then echo "turbo:      $tf = $(cat "$tf")  (intel no_turbo=1 / boost=0 means OFF)"; fi
  echo "SMT:        $(cat $SYS/smt/control 2>/dev/null || echo n/a)"
  echo "isolated:   $(cat $SYS/isolated 2>/dev/null)"
  echo "nohz_full:  $(cat $SYS/nohz_full 2>/dev/null)"
  [[ -f /sys/devices/cpu_atom/cpus ]] && echo "E-cores:    $(cat /sys/devices/cpu_atom/cpus)  (do not benchmark on these)"
  [[ -f /sys/devices/cpu_core/cpus ]] && echo "P-cores:    $(cat /sys/devices/cpu_core/cpus)"
  echo "THP:        $(cat /sys/kernel/mm/transparent_hugepage/enabled)"
  echo "cmdline:    $(cat /proc/cmdline)"
}

apply() {
  [[ $EUID -eq 0 ]] || { echo "apply needs root" >&2; exit 1; }
  if [[ ! -f $STATE ]]; then
    {
      echo "GOV=$(cat $SYS/cpu0/cpufreq/scaling_governor 2>/dev/null || true)"
      local tf; tf=$(turbo_file || true)
      [[ -n ${tf:-} ]] && echo "TURBO_FILE=$tf" && echo "TURBO_VAL=$(cat "$tf")"
      echo "SMT=$(cat $SYS/smt/control 2>/dev/null || true)"
    } > "$STATE"
  fi
  for g in $SYS/cpu*/cpufreq/scaling_governor; do echo performance > "$g"; done
  local tf; tf=$(turbo_file || true)
  if [[ ${tf:-} == */no_turbo ]]; then echo 1 > "$tf"; elif [[ -n ${tf:-} ]]; then echo 0 > "$tf"; fi
  if [[ ${1:-} == --no-smt && -f $SYS/smt/control ]]; then echo off > $SYS/smt/control; fi
  status
}

restore() {
  [[ $EUID -eq 0 ]] || { echo "restore needs root" >&2; exit 1; }
  [[ -f $STATE ]] || { echo "nothing to restore"; exit 0; }
  # shellcheck disable=SC1090
  source "$STATE"
  if [[ -n ${SMT:-} && -f $SYS/smt/control && $SMT != notsupported ]]; then echo "$SMT" > $SYS/smt/control || true; fi
  if [[ -n ${GOV:-} ]]; then for g in $SYS/cpu*/cpufreq/scaling_governor; do echo "$GOV" > "$g"; done; fi
  if [[ -n ${TURBO_FILE:-} ]]; then echo "$TURBO_VAL" > "$TURBO_FILE"; fi
  rm -f "$STATE"
  status
}

case "${1:-status}" in
  status) status ;;
  apply) shift; apply "$@" ;;
  restore) restore ;;
  *) echo "usage: $0 status | apply [--no-smt] | restore" >&2; exit 2 ;;
esac

#!/usr/bin/env bash
# Prints the machine code of each queue's push/pop (capacity 1024), so code
# generation can be compared between queues and compilers.
#
#   tools/asm.sh BUILD_DIR [FILTER]     e.g. tools/asm.sh build-gcc push8
#   tools/asm.sh BUILD_DIR --count      instruction count per probe only
set -euo pipefail
build=${1:?usage: tools/asm.sh BUILD_DIR [FILTER|--count]}
filter=${2:-}
lib="$build/libspscrb_asm_probes.a"
[[ -f $lib ]] || { echo "missing $lib (build the spscrb_asm_probes target)" >&2; exit 1; }

syms=$(nm --defined-only "$lib" | awk '$2=="T" && $3 ~ /^probe_/ {print $3}' | sort)
for s in $syms; do
  [[ -n $filter && $filter != --count && $s != *"$filter"* ]] && continue
  body=$(objdump -d --no-show-raw-insn -M intel --disassemble="$s" "$lib" \
         | sed -n "/<$s>:/,/^$/p" | grep -E '^\s+[0-9a-f]+:' || true)
  n=$(printf '%s\n' "$body" | grep -c . || true)
  if [[ $filter == --count ]]; then
    printf '%-32s %3d instructions\n' "$s" "$n"
  else
    echo "== $s ($n instructions)"
    printf '%s\n' "$body" | sed -E 's/^\s+[0-9a-f]+:\s+//'
    echo
  fi
done

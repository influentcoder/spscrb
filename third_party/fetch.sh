#!/usr/bin/env bash
# Re-downloads the vendored baseline queue headers at their pinned versions.
# The fetched files are committed so builds never need the network.
set -euo pipefail
cd "$(dirname "$0")"

gh_raw() { curl -fsSL "https://raw.githubusercontent.com/$1/$2/$3" -o "$4"; }

# rigtorp/SPSCQueue (MIT)
RIGTORP_REF=v2.0.1
mkdir -p rigtorp/rigtorp
gh_raw rigtorp/SPSCQueue "$RIGTORP_REF" include/rigtorp/SPSCQueue.h rigtorp/rigtorp/SPSCQueue.h
gh_raw rigtorp/SPSCQueue "$RIGTORP_REF" LICENSE rigtorp/LICENSE

# cameron314/readerwriterqueue (Simplified BSD)
MOODYCAMEL_REF=v1.0.7
mkdir -p moodycamel
for f in readerwriterqueue.h readerwritercircularbuffer.h atomicops.h LICENSE.md; do
  gh_raw cameron314/readerwriterqueue "$MOODYCAMEL_REF" "$f" "moodycamel/$f"
done

# max0x7ba/atomic_queue (MIT)
ATOMIC_QUEUE_REF=v1.9.4
mkdir -p atomic_queue/atomic_queue
for f in atomic_queue.h defs.h spinlock.h barrier.h; do
  gh_raw max0x7ba/atomic_queue "$ATOMIC_QUEUE_REF" "include/atomic_queue/$f" "atomic_queue/atomic_queue/$f" || rm -f "atomic_queue/atomic_queue/$f"
done
gh_raw max0x7ba/atomic_queue "$ATOMIC_QUEUE_REF" LICENSE atomic_queue/LICENSE

# facebook/folly ProducerConsumerQueue (Apache-2.0). Only this one header is
# vendored; folly_shim/ provides the tiny bit of folly it includes.
FOLLY_REF=v2026.12.07.00
mkdir -p folly/folly
gh_raw facebook/folly "$FOLLY_REF" folly/ProducerConsumerQueue.h folly/folly/ProducerConsumerQueue.h
gh_raw facebook/folly "$FOLLY_REF" LICENSE folly/LICENSE

cat > VERSIONS <<V
rigtorp/SPSCQueue          $RIGTORP_REF
cameron314/readerwriterqueue $MOODYCAMEL_REF
max0x7ba/atomic_queue      $ATOMIC_QUEUE_REF
facebook/folly             $FOLLY_REF
V
echo done

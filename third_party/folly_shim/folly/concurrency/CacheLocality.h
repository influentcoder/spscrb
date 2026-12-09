// Minimal stand-in for folly/concurrency/CacheLocality.h: provides only what
// folly/ProducerConsumerQueue.h needs, with folly's x86-64 value (128 bytes,
// covering the adjacent-line prefetcher pair).
#pragma once
#include <cstddef>
namespace folly {
inline constexpr std::size_t hardware_destructive_interference_size = 128;
} // namespace folly

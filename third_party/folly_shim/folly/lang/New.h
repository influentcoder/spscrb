// Minimal stand-in for folly/lang/New.h (aligned operator_new/operator_delete).
#pragma once
#include <cstddef>
#include <new>
namespace folly {
inline void* operator_new(std::size_t n, std::align_val_t a) {
  return ::operator new(n, a);
}
inline void operator_delete(void* p, std::align_val_t a) noexcept {
  ::operator delete(p, a);
}
} // namespace folly

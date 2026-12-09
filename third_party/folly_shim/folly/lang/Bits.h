// Minimal stand-in for folly/lang/Bits.h (only nextPowTwo).
#pragma once
#include <bit>
#include <type_traits>
namespace folly {
template <class T>
constexpr T nextPowTwo(T v) noexcept {
  static_assert(std::is_unsigned_v<T>);
  return v ? std::bit_ceil(v) : T{1};
}
} // namespace folly

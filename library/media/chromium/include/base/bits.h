// Chromium's bit operations.
#pragma once
#include <base/logging.h>
#include <base/numerics/safe_conversions.h>
#include <bit>
#include <concepts>
#include <cstdint>

namespace base::bits {
template <std::unsigned_integral T> constexpr bool IsPowerOfTwo(T value) {
  return std::has_single_bit(value);
}
template <std::signed_integral T> constexpr bool IsPowerOfTwo(T value) {
  return value > 0 && std::has_single_bit(static_cast<std::make_unsigned_t<T>>(value));
}
template <typename T> constexpr T AlignUp(T size, T alignment) {
  return (size + alignment - 1) & ~(alignment - 1);
}
template <typename T> constexpr T AlignDown(T size, T alignment) { return size & ~(alignment - 1); }
// The power of two at or below `n`'s, as a number of bits; -1 for 0.
constexpr int Log2Floor(uint32_t n) { return 31 - std::countl_zero(n); }
// The power of two at or above `n`'s, as a number of bits; -1 for 0.
constexpr int Log2Ceiling(uint32_t n) { return n == 0 ? -1 : 32 - std::countl_zero(n - 1); }
template <typename T> constexpr int CountLeadingZeroBits(T value) {
  return std::countl_zero(value);
}
template <typename T> constexpr int CountTrailingZeroBits(T value) {
  return std::countr_zero(value);
}
template <typename T> constexpr T LeftmostBit() { return T(1) << (sizeof(T) * 8 - 1); }
} // namespace base::bits

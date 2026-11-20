// Chromium's conversions between integers and their bytes in a byte order.
#pragma once
#include <array>
#include <base/containers/span.h>
#include <bit>
#include <cstdint>
#include <cstring>

namespace base {
namespace internal {
template <typename T, bool Big> constexpr T fromBytes(span<const uint8_t, sizeof(T)> bytes) {
  T value = 0;
  for (size_t index = 0; index < sizeof(T); ++index) {
    auto shift = Big ? (sizeof(T) - 1 - index) * 8 : index * 8;
    value |= static_cast<T>(static_cast<T>(bytes[index]) << shift);
  }
  return value;
}
template <typename T, bool Big> constexpr std::array<uint8_t, sizeof(T)> toBytes(T value) {
  std::array<uint8_t, sizeof(T)> bytes{};
  for (size_t index = 0; index < sizeof(T); ++index) {
    auto shift = Big ? (sizeof(T) - 1 - index) * 8 : index * 8;
    bytes[index] = static_cast<uint8_t>(value >> shift);
  }
  return bytes;
}
} // namespace internal

#define BYTE_CONVERSIONS(Name, T)                                                                  \
  constexpr T Name##FromLittleEndian(span<const uint8_t, sizeof(T)> bytes) {                       \
    return internal::fromBytes<T, false>(bytes);                                                   \
  }                                                                                                \
  constexpr T Name##FromBigEndian(span<const uint8_t, sizeof(T)> bytes) {                          \
    return internal::fromBytes<T, true>(bytes);                                                    \
  }                                                                                                \
  constexpr std::array<uint8_t, sizeof(T)> Name##ToLittleEndian(T value) {                         \
    return internal::toBytes<T, false>(value);                                                     \
  }                                                                                                \
  constexpr std::array<uint8_t, sizeof(T)> Name##ToBigEndian(T value) {                            \
    return internal::toBytes<T, true>(value);                                                      \
  }
BYTE_CONVERSIONS(U8, uint8_t)
BYTE_CONVERSIONS(U16, uint16_t)
BYTE_CONVERSIONS(U32, uint32_t)
BYTE_CONVERSIONS(U64, uint64_t)
BYTE_CONVERSIONS(I8, int8_t)
BYTE_CONVERSIONS(I16, int16_t)
BYTE_CONVERSIONS(I32, int32_t)
BYTE_CONVERSIONS(I64, int64_t)
#undef BYTE_CONVERSIONS
} // namespace base

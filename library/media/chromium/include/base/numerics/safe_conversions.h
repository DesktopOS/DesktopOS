// Chromium's checked and saturating conversions between numbers.
#pragma once
#include <base/logging.h>
#include <cmath>
#include <concepts>
#include <limits>
#include <type_traits>
#include <utility>

namespace base {
// Whether `value` can be held exactly by a Dst: in its range, for an integer or a float.
template <typename Dst, typename Src> constexpr bool IsValueInRangeForNumericType(Src value) {
  if constexpr (std::is_enum_v<Src>) {
    return IsValueInRangeForNumericType<Dst>(std::to_underlying(value));
  } else if constexpr (std::integral<Dst> && std::integral<Src>) {
    return std::in_range<Dst>(value);
  } else if constexpr (std::integral<Dst>) {
    return value >= static_cast<Src>(std::numeric_limits<Dst>::lowest()) &&
           value <= static_cast<Src>(std::numeric_limits<Dst>::max());
  } else {
    return value >= std::numeric_limits<Dst>::lowest() && value <= std::numeric_limits<Dst>::max();
  }
}

// A conversion that ends the program when the value does not fit.
template <typename Dst, typename Src> constexpr Dst checked_cast(Src value) {
  CHECK(IsValueInRangeForNumericType<Dst>(value));
  return static_cast<Dst>(value);
}

// A conversion Chromium checks at compile time to always fit; the compiler's warnings check it
// here.
template <typename Dst, typename Src> constexpr Dst strict_cast(Src value) {
  return static_cast<Dst>(value);
}

// The nearest value a Dst holds: the limit it passes, or 0 for not a number.
template <typename Dst, typename Src> constexpr Dst saturated_cast(Src value) {
  if constexpr (std::is_floating_point_v<Src>) {
    if (std::isnan(value)) {
      return 0;
    }
  }
  if (IsValueInRangeForNumericType<Dst>(value)) {
    return static_cast<Dst>(value);
  }
  return value < Src{} ? std::numeric_limits<Dst>::lowest() : std::numeric_limits<Dst>::max();
}

template <typename Dst = int, typename Src> constexpr Dst ClampFloor(Src value) {
  return saturated_cast<Dst>(std::floor(value));
}
template <typename Dst = int, typename Src> constexpr Dst ClampCeil(Src value) {
  return saturated_cast<Dst>(std::ceil(value));
}
template <typename Dst = int, typename Src> constexpr Dst ClampRound(Src value) {
  return saturated_cast<Dst>(std::round(value));
}
} // namespace base

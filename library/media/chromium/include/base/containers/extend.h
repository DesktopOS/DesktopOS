// Chromium's Extend: appending a range to a vector.
#pragma once
#include <base/containers/span.h>
#include <vector>

namespace base {
template <typename T, typename R> void Extend(std::vector<T> &into, R &&range) {
  into.insert(into.end(), std::ranges::begin(range), std::ranges::end(range));
}
} // namespace base

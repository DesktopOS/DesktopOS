// Chromium's Contains.
#pragma once
#include <algorithm>

namespace base {
template <typename Container, typename Value>
constexpr bool Contains(const Container &container, const Value &value) {
  if constexpr (requires { container.contains(value); }) {
    return container.contains(value);
  } else {
    return std::ranges::find(container, value) != std::ranges::end(container);
  }
}
} // namespace base

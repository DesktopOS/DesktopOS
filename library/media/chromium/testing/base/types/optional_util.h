// Chromium's OptionalUnwrapTo: takes an optional's value, if it has one, into `out`.
#pragma once
#include <optional>
#include <utility>

namespace base {
template <typename T, typename U> bool OptionalUnwrapTo(std::optional<T> &&value, U &out) {
  if (!value) {
    return false;
  }
  out = std::move(*value);
  return true;
}
} // namespace base

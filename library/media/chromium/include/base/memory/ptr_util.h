// Chromium's WrapUnique: a unique_ptr owning an object already made.
#pragma once
#include <memory>

namespace base {
template <typename T> std::unique_ptr<T> WrapUnique(T *pointer) {
  return std::unique_ptr<T>(pointer);
}
} // namespace base

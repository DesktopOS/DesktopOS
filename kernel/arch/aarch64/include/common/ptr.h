#pragma once

#include <assert.h>
#include <stddef.h>

namespace desktop::kernel {

template <class T> T addPtr(T ptr, size_t offset) {
  return reinterpret_cast<T>(reinterpret_cast<size_t>(ptr) + offset);
}

template <class T> bool isPowerOf2(T value) { return value && !(value & (value - 1)); }

template <class T> T alignDown(T value, T alignment) {
  assert(isPowerOf2(alignment));
  return value & ~(alignment - 1);
}

template <class T> T alignUp(T value, T alignment) {
  assert(isPowerOf2(alignment));
  return (value + alignment - 1) & -alignment;
}

} // namespace desktop::kernel
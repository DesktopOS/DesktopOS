// Chromium's aligned allocation.
#pragma once
#include <cstdlib>

namespace base {
inline void *AlignedAlloc(size_t size, size_t alignment) {
  return std::aligned_alloc(alignment, (size + alignment - 1) / alignment * alignment);
}
inline void AlignedFree(void *pointer) { std::free(pointer); }
struct AlignedFreeDeleter {
  void operator()(void *pointer) const { AlignedFree(pointer); }
};
} // namespace base

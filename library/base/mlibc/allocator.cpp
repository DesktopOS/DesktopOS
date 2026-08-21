#include <mlibc/allocator.hpp>

#include "mimalloc_api.h"

namespace {
MemoryAllocator allocator;
constexpr size_t kFundamentalAlignment = 16;
} // namespace

MemoryAllocator &getAllocator() { return allocator; }

void *MemoryAllocator::allocate(size_t size) {
  return size < kFundamentalAlignment ? mi_malloc_aligned(size, kFundamentalAlignment)
                                      : mi_malloc(size);
}

void *MemoryAllocator::allocate_aligned(size_t size, size_t alignment) {
  return mi_malloc_aligned(size, alignment);
}

void *MemoryAllocator::allocate_zeroed(size_t count, size_t size) {
  size_t total = 0;
  if (__builtin_mul_overflow(count, size, &total)) {
    return nullptr;
  }
  return total < kFundamentalAlignment ? mi_calloc_aligned(count, size, kFundamentalAlignment)
                                       : mi_calloc(count, size);
}

void MemoryAllocator::free(void *ptr) { mi_free(ptr); }

void MemoryAllocator::deallocate(void *ptr, size_t) { mi_free(ptr); }

void *MemoryAllocator::reallocate(void *ptr, size_t size) {
  return size < kFundamentalAlignment ? mi_realloc_aligned(ptr, size, kFundamentalAlignment)
                                      : mi_realloc(ptr, size);
}

size_t MemoryAllocator::get_size(void *ptr) { return mi_usable_size(ptr); }

namespace mlibc {
void allocatorThreadInit() { mi_thread_init(); }

void allocatorThreadDone() { mi_thread_done(); }
} // namespace mlibc

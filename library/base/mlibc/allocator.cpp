#include <mlibc/allocator.hpp>

#include <string.h>

#include "guarded.h"
#include "mimalloc_api.h"

namespace {
MemoryAllocator allocator;
constexpr size_t kFundamentalAlignment = 16;

using desktop::base::GuardedHeap;
using desktop::base::GuardedHeapStarted;

// A sampled allocation, or null for the usual case of none, and for one the guarded heap could not
// satisfy (too large for a slot, or every slot in use).
inline void *sampled(size_t size, size_t alignment) {
  if (__builtin_expect(GuardedHeapStarted && GuardedHeap.shouldSample(), 0)) {
    return GuardedHeap.allocate(size, alignment);
  }
  return nullptr;
}
} // namespace

MemoryAllocator &getAllocator() { return allocator; }

void *MemoryAllocator::allocate(size_t size) {
  if (auto *guarded = sampled(size, kFundamentalAlignment)) {
    return guarded;
  }

  return size < kFundamentalAlignment ? mi_malloc_aligned(size, kFundamentalAlignment)
                                      : mi_malloc(size);
}

void *MemoryAllocator::allocate_aligned(size_t size, size_t alignment) {
  if (auto *guarded = sampled(size, alignment)) {
    return guarded;
  }

  return mi_malloc_aligned(size, alignment);
}

void *MemoryAllocator::allocate_zeroed(size_t count, size_t size) {
  size_t total = 0;
  if (__builtin_mul_overflow(count, size, &total)) {
    return nullptr;
  }

  if (auto *guarded = sampled(total, kFundamentalAlignment)) {
    memset(guarded, 0, total);
    return guarded;
  }

  return total < kFundamentalAlignment ? mi_calloc_aligned(count, size, kFundamentalAlignment)
                                       : mi_calloc(count, size);
}

void MemoryAllocator::free(void *ptr) {
  if (__builtin_expect(GuardedHeap.pointerIsMine(ptr), 0)) {
    GuardedHeap.deallocate(ptr);
    return;
  }

  mi_free(ptr);
}

void MemoryAllocator::deallocate(void *ptr, size_t) { free(ptr); }

void *MemoryAllocator::reallocate(void *ptr, size_t size) {
  if (__builtin_expect(GuardedHeap.pointerIsMine(ptr), 0)) {
    auto *moved = allocate(size);
    if (moved) {
      auto old = GuardedHeap.getSize(ptr);
      memcpy(moved, ptr, size < old ? size : old);
      GuardedHeap.deallocate(ptr);
    }
    return moved;
  }

  return size < kFundamentalAlignment ? mi_realloc_aligned(ptr, size, kFundamentalAlignment)
                                      : mi_realloc(ptr, size);
}

size_t MemoryAllocator::get_size(void *ptr) {
  if (__builtin_expect(GuardedHeap.pointerIsMine(ptr), 0)) {
    return GuardedHeap.getSize(ptr);
  }

  return mi_usable_size(ptr);
}

namespace mlibc {
void allocatorThreadInit() { mi_thread_init(); }

void allocatorThreadDone() { mi_thread_done(); }
} // namespace mlibc

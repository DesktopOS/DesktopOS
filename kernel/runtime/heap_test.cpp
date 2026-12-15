/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Kernel heap self test
 *   Desktop Kernel Core Component
 **********************************************************/
#include <kernel/debug.h>
#include <kernel/heap.h>
#include <kernel/memory.h>

#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

namespace desktop::kernel {

#ifdef DBG
namespace {

// Takes every page there is, then every small allocation the heap still has. malloc then has to
// return null rather than throw, since an exception is allocated from the heap too and throwing it
// would come back here without end. One thrown for want of memory has to arrive all the same.
void testExhausted() {
  physaddr_t pages = 0;
  for (unsigned order = kMaxAllocationOrder + 1; order--;) {
    while (auto block = tryAllocatePages(order, false)) {
      *static_cast<physaddr_t *>(physicalAddressToVirtual(block)) = pages;
      pages = block;
    }
  }

  void *allocations = nullptr;
  for (size_t size = 16; size <= 1024; size += 16) {
    while (auto pointer = malloc(size)) {
      *static_cast<void **>(pointer) = allocations;
      allocations = pointer;
    }
  }

  auto caught = false;
  try {
    (void)allocatePage(false);
  } catch (const OutOfMemoryException &) {
    caught = true;
  }
  assert(caught);

  while (allocations) {
    auto next = *static_cast<void **>(allocations);
    free(allocations);
    allocations = next;
  }
  while (pages) {
    auto next = *static_cast<physaddr_t *>(physicalAddressToVirtual(pages));
    freePage(pages);
    pages = next;
  }
}
} // namespace

void heapSelfTest() {
  constexpr size_t kSizes[] = {0,   1,    16,   17,   48,    95,    256,
                               513, 1024, 3072, 8192, 16384, 16385, 65536};
  void *allocations[sizeof(kSizes) / sizeof(kSizes[0])]{};

  for (size_t i = 0; i < sizeof(kSizes) / sizeof(kSizes[0]); ++i) {
    allocations[i] = malloc(kSizes[i]);
    assert(allocations[i]);
    assert(!(reinterpret_cast<uintptr_t>(allocations[i]) & 15));
    memset(allocations[i], static_cast<int>(i), kSizes[i]);
  }

  for (size_t i = 0; i < sizeof(kSizes) / sizeof(kSizes[0]); ++i) {
    auto bytes = static_cast<unsigned char *>(allocations[i]);
    for (size_t j = 0; j < kSizes[i]; ++j) {
      assert(bytes[j] == static_cast<unsigned char>(i));
    }
    free(allocations[i]);
  }

  // calloc and posix_memalign through pointers the compiler cannot see through. It knows them, so
  // it would take calloc's memory as zero without reading it, and an allocation compared only with
  // null as having succeeded without making it.
  void *(*volatile zeroing)(size_t, size_t) = calloc;
  int (*volatile aligning)(void **, size_t, size_t) = posix_memalign;
  auto zeroed = static_cast<unsigned char *>(zeroing(4096, 2));
  assert(zeroed);
  for (size_t i = 0; i < 8192; ++i) {
    assert(!zeroed[i]);
  }
  free(zeroed);
  assert(!zeroing(SIZE_MAX, 2));

  auto growing = static_cast<unsigned char *>(malloc(127));
  assert(growing);
  memset(growing, 0x5a, 127);
  auto grown = static_cast<unsigned char *>(realloc(growing, 32768));
  assert(grown);
  growing = grown;
  for (size_t i = 0; i < 127; ++i) {
    assert(growing[i] == 0x5a);
  }
  free(growing);

  for (size_t alignment = sizeof(void *); alignment <= size_t{1024} * 1024; alignment <<= 1) {
    void *aligned = nullptr;
    assert(!posix_memalign(&aligned, alignment, alignment));
    assert(aligned);
    assert(!(reinterpret_cast<uintptr_t>(aligned) & (alignment - 1)));
    free(aligned);
  }

  void *unchanged = reinterpret_cast<void *>(1);
  assert(aligning(&unchanged, 3, 64) == EINVAL);
  assert(unchanged == reinterpret_cast<void *>(1));

  testExhausted();
  DbgPrintf("Kernel heap self test passed");
}
#endif

} // namespace desktop::kernel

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

#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

namespace desktop::kernel {

#ifdef DBG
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

  auto zeroed = static_cast<unsigned char *>(calloc(4096, 2));
  assert(zeroed);
  for (size_t i = 0; i < 8192; ++i) {
    assert(!zeroed[i]);
  }
  free(zeroed);
  assert(!calloc(SIZE_MAX, 2));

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
  assert(posix_memalign(&unchanged, 3, 64) == EINVAL);
  assert(unchanged == reinterpret_cast<void *>(1));
  DbgPrintf("Kernel heap self test passed");
}
#endif

} // namespace desktop::kernel

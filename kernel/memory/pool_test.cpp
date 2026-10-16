/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Pool allocator self test
 *   Desktop Kernel Core Component
 **********************************************************/
#include "memory_int.h"

#ifdef DBG
namespace desktop::kernel {
namespace {

// Blocks of each order held at once. Four, because merging a pair from the lower side and from the
// upper side are different paths, and four blocks exercise both.
constexpr size_t kBlocksPerOrder = 4;

// The largest order tested. Well below the pool's largest block (four of those would exceed the
// pool), but high enough to cover the kernel heap's allocations too large for a slab.
constexpr unsigned kHighestTestOrder = 7;

struct Snapshot {
  size_t pages;
  uint64_t committed;
  uint32_t blocks[kPoolOrderCount];
};

// Commits every held block, writes a value identifying its order, and reads it back. This catches
// overlapping reservations, the one failure that leaves every counter correct.
//
// Only the requested pages are committed. The rest of each block is address space taken by
// rounding, with nothing mapped; touching it would fault.
void fillAndCheck(void *const *blocks, size_t pages) {
  for (size_t i = 0; i < kBlocksPerOrder; ++i) {
    memset(blocks[i], static_cast<int>(i + 1), pages * kPageSize);
  }

  for (size_t i = 0; i < kBlocksPerOrder; ++i) {
    auto bytes = static_cast<const uint8_t *>(blocks[i]);
    for (size_t offset = 0; offset < pages * kPageSize; ++offset) {
      if (bytes[offset] != i + 1) {
        panic("The pool allocator handed out one reservation twice");
      }
    }
  }
}
} // namespace

// Runs once, from initializeMemory, after the kernel address space is loaded, since reserving a
// mapping builds page tables in the live tables.
//
// Unlike the physical allocator's test, this cannot assume an empty pool: the early device mappings
// are already reservations. So it compares against its own snapshot.
void poolSelfTest() {
  Snapshot before;
  Snapshot after;

  auto takeSnapshot = [](Snapshot &snapshot) {
    snapshot.pages = poolFreePages();
    snapshot.committed = kernelPageCount(KernelUse::kHeap);
    for (unsigned order = 0; order < kPoolOrderCount; ++order) {
      snapshot.blocks[order] = poolFreeBlocks(order);
    }
  };

  takeSnapshot(before);

  for (unsigned order = 0; order <= kHighestTestOrder; ++order) {
    void *blocks[kBlocksPerOrder];

    // One page short of the block, so rounding is exercised and each block keeps an unmapped page.
    // Not below order two, where one page short is a block of the lower order, not a rounded
    // request.
    auto pages = (order < 2) ? (size_t{1} << order) : ((size_t{1} << order) - 1);

    auto committed = kernelPageCount(KernelUse::kHeap);
    for (size_t i = 0; i < countof(blocks); ++i) {
      blocks[i] = allocatePool(pages * kPageSize, MemoryPermissions::kReadWrite, KernelUse::kHeap);

      if (reinterpret_cast<uintptr_t>(blocks[i]) % (uint64_t{kPageSize} << order)) {
        panic("The pool allocator returned a misaligned reservation");
      }
    }

    if (kernelPageCount(KernelUse::kHeap) != committed + countof(blocks) * pages) {
      panic("The pool allocator miscounted the pages it committed");
    }

    fillAndCheck(blocks, pages);

    // Out of order, so blocks merge with their buddies from both directions.
    freePool(blocks[2], KernelUse::kHeap);
    freePool(blocks[0], KernelUse::kHeap);
    freePool(blocks[3], KernelUse::kHeap);
    freePool(blocks[1], KernelUse::kHeap);
  }

  // A reservation with nothing behind it, as for a kernel stack's guard page: the first page stays
  // unmapped and the rest is committed and released separately.
  auto guarded = reserveMapping(size_t{5} * kPageSize);
  commitPages(addPtr(guarded, kPageSize), size_t{4} * kPageSize, MemoryPermissions::kReadWrite,
              KernelUse::kHeap);
  memset(addPtr(guarded, kPageSize), 0, size_t{4} * kPageSize);
  decommitPages(addPtr(guarded, kPageSize), size_t{4} * kPageSize, KernelUse::kHeap);
  freeReservation(guarded);

  takeSnapshot(after);

  if (after.pages != before.pages) {
    panic("The pool allocator lost address space");
  }

  // Nothing else runs yet, so everything committed above has been released and counted as such.
  if (after.committed != before.committed) {
    panic("The pool allocator miscounted the pages it committed");
  }

  for (unsigned order = 0; order < kPoolOrderCount; ++order) {
    if (after.blocks[order] != before.blocks[order]) {
      panic("The pool allocator failed to coalesce");
    }
  }

  DbgPrintf("Pool allocator self test passed up to order %u", kHighestTestOrder);
}
} // namespace desktop::kernel
#endif

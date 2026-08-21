/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Pool allocator self test
 *   Desktop Kernel Core Component
 **********************************************************/
#include "memory_int.h"

#ifdef DBG
namespace desktop::kernel {
namespace {

// How many blocks of each order the test takes at once. Four, because merging a pair from the lower
// side and merging it from the upper side are different paths and four blocks exercise both.
constexpr size_t kBlocksPerOrder = 4;

// The largest order the test asks for. Well below the pool's own largest block, because four blocks
// of that would be four times the pool -- and high enough to reach the sizes the kernel heap asks
// for when an allocation is too large for a slab.
constexpr unsigned kHighestTestOrder = 7;

struct Snapshot {
  size_t pages;
  uint32_t blocks[kPoolOrderCount];
};

// Every block the test holds, committed and written over with a value that names its order, then
// read back. Two reservations that overlap is the failure this catches, and it is the one failure
// that leaves every counter looking right.
//
// Only the pages that were asked for are committed. The rest of the block is address space the
// rounding took and nothing is mapped there, which is the point: touching it would fault.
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

// Runs once, from initializeMemory, after the kernel address space is the one loaded -- reserving a
// mapping builds page tables, and it builds them in whichever tables are live.
//
// Unlike the physical allocator's test this one cannot assume it is starting from nothing: the
// early device mappings are already reservations by the time it runs. So it compares against a
// snapshot of its own, which is the same assertion in a different frame of reference.
void poolSelfTest() {
  Snapshot before;
  Snapshot after;

  auto takeSnapshot = [](Snapshot &snapshot) {
    snapshot.pages = poolFreePages();
    for (unsigned order = 0; order < kPoolOrderCount; ++order) {
      snapshot.blocks[order] = poolFreeBlocks(order);
    }
  };

  takeSnapshot(before);

  for (unsigned order = 0; order <= kHighestTestOrder; ++order) {
    void *blocks[kBlocksPerOrder];

    // One page short of the block, so that the rounding is exercised rather than sidestepped and
    // every block still has a page of itself left unmapped. Not below order two, where a page short
    // is a block of the order below and would be asking for the wrong thing rather than for a
    // rounded one.
    auto pages = (order < 2) ? (size_t{1} << order) : ((size_t{1} << order) - 1);

    for (size_t i = 0; i < countof(blocks); ++i) {
      blocks[i] = allocatePool(pages * kPageSize, MemoryPermissions::kReadWrite);

      if (reinterpret_cast<uintptr_t>(blocks[i]) % (uint64_t{kPageSize} << order)) {
        panic("The pool allocator returned a misaligned reservation");
      }
    }

    fillAndCheck(blocks, pages);

    // Out of order, so that a block is merged with its buddy from both directions.
    freePool(blocks[2]);
    freePool(blocks[0]);
    freePool(blocks[3]);
    freePool(blocks[1]);
  }

  // A reservation with nothing behind it, which is how a kernel stack gets its guard page: the
  // first page stays unmapped and the rest is committed and given back separately.
  auto guarded = reserveMapping(size_t{5} * kPageSize);
  commitPages(addPtr(guarded, kPageSize), size_t{4} * kPageSize, MemoryPermissions::kReadWrite);
  memset(addPtr(guarded, kPageSize), 0, size_t{4} * kPageSize);
  decommitPages(addPtr(guarded, kPageSize), size_t{4} * kPageSize);
  freeReservation(guarded);

  takeSnapshot(after);

  if (after.pages != before.pages) {
    panic("The pool allocator lost address space");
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

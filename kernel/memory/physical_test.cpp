/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Physical allocator self test
 *   Desktop Kernel Core Component
 **********************************************************/
#include "memory_int.h"

#ifdef DBG
namespace desktop::kernel {
namespace {

// Blocks of each order held at once. Four, because merging a pair from the lower side and from the
// upper side are different paths, and four blocks exercise both.
constexpr size_t kBlocksPerOrder = 4;

struct Snapshot {
  uint64_t pages;
  uint32_t blocks[kMaxRegions][kOrderCount];
};

void takeSnapshot(Snapshot &snapshot) {
  snapshot.pages = 0;

  for (size_t i = 0; i < RegionCount; ++i) {
    snapshot.pages += Regions[i].freePages;

    for (unsigned order = 0; order < kOrderCount; ++order) {
      snapshot.blocks[i][order] = Regions[i].freeBlocks[order];
    }
  }
}

// Writes a value identifying the order into every held block and reads it back. This catches
// overlapping blocks, the one failure that leaves every counter correct.
void fillAndCheck(const physaddr_t *blocks, unsigned order) {
  for (size_t i = 0; i < kBlocksPerOrder; ++i) {
    if (blocks[i] % bytesInOrder(order)) {
      panic("The physical allocator returned a misaligned block");
    }

    auto info = getPageInfo(blocks[i]);
    if (!info || (info->state != PageState::kInUse) || (info->order != order)) {
      panic("The physical allocator did not record a block it handed out");
    }

    memset(physicalAddressToVirtual(blocks[i]), static_cast<int>(order + 1), bytesInOrder(order));
  }

  for (size_t i = 0; i < kBlocksPerOrder; ++i) {
    auto bytes = static_cast<const uint8_t *>(physicalAddressToVirtual(blocks[i]));
    for (uint64_t offset = 0; offset < bytesInOrder(order); ++offset) {
      if (bytes[offset] != order + 1) {
        panic("The physical allocator handed out one block twice");
      }
    }
  }
}
} // namespace

// Runs once, from initializeMemory, on an untouched heap, so it can assert that every block count
// returns exactly to its starting value. The free page total alone proves nothing: a heap shattered
// into single pages has the same total.
void physicalSelfTest() {
  // Static rather than on the stack: a Snapshot is kMaxRegions by kOrderCount counters, and two
  // exceed InitialStack several times over; the overflow would corrupt the .bss after the stack and
  // fault much later on another processor. Runs once, on the boot processor, with nothing to race.
  static Snapshot before;
  static Snapshot after;

  takeSnapshot(before);

  auto highest = 0u;
  for (unsigned order = 0; order <= kMaxOrder; ++order) {
    physaddr_t blocks[kBlocksPerOrder];
    size_t taken = 0;

    try {
      for (; taken < countof(blocks); ++taken) {
        blocks[taken] = allocatePages(order, false, kNoAddressLimit);
      }
    } catch (OutOfMemoryException &) {
      // The machine is too small for this order, which is fine. Free what was taken and stop.
      for (size_t i = 0; i < taken; ++i) {
        freePage(blocks[i]);
      }

      break;
    }

    fillAndCheck(blocks, order);
    highest = order;

    // Out of order, so blocks merge with their buddies from both directions.
    freePage(blocks[2]);
    freePage(blocks[0]);
    freePage(blocks[3]);
    freePage(blocks[1]);
  }

  auto zeroed = allocatePage(true);
  auto bytes = static_cast<const uint8_t *>(physicalAddressToVirtual(zeroed));
  for (unsigned i = 0; i < kPageSize; ++i) {
    if (bytes[i]) {
      panic("The physical allocator returned a page that was not zeroed");
    }
  }

  freePage(zeroed);

  // A split block's pages are blocks of their own, freed one at a time, odd ones first so each
  // even page's free merges with its buddy and the merges climb back to the whole block.
  constexpr unsigned kSplitOrder = 4;
  auto split = allocateSplitPages(kSplitOrder, false, kNoAddressLimit);
  if (!split || (split % bytesInOrder(kSplitOrder))) {
    panic("The physical allocator did not split a free block");
  }

  for (uint32_t i = 0; i < pagesInOrder(kSplitOrder); ++i) {
    auto info = getPageInfo(split + i * kPageSize);
    if ((info->state != PageState::kInUse) || info->order) {
      panic("The physical allocator left a split page as part of its block");
    }
  }

  for (auto parity : {1u, 0u}) {
    for (uint32_t i = parity; i < pagesInOrder(kSplitOrder); i += 2) {
      freePage(split + i * kPageSize);
    }
  }

  // A limited request is satisfied from below the limit, if the machine has memory there.
  if (Regions[0].base < 0x100000000) {
    auto low = allocatePages(0, false, 0x100000000);
    if (low >= 0x100000000) {
      panic("The physical allocator ignored an address bound");
    }

    freePage(low);
  }

  takeSnapshot(after);

  if (after.pages != before.pages) {
    panic("The physical allocator lost pages");
  }

  for (size_t i = 0; i < RegionCount; ++i) {
    for (unsigned order = 0; order < kOrderCount; ++order) {
      if (after.blocks[i][order] != before.blocks[i][order]) {
        panic("The physical allocator failed to coalesce");
      }
    }
  }

  DbgPrintf("Physical allocator self test passed up to order %u", highest);
}
} // namespace desktop::kernel
#endif

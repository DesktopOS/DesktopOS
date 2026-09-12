/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Physical allocator self test
 *   Desktop Kernel Core Component
 **********************************************************/
#include "memory_int.h"

#ifdef DBG
namespace desktop::kernel {
namespace {

// How many blocks of each order the test takes at once. Four, because merging a pair from the
// lower side and merging it from the upper side are different paths and four blocks exercise both.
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

// Every block of every order the test holds, written over with a value that names the order and
// then read back. Two blocks that overlap is the failure this catches, and it is the one failure
// that leaves every counter looking right.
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

// Runs once, from initializeMemory, on a heap nothing has touched yet. That is what lets it assert
// that every block count comes back exactly as it was: a free page total returning to where it
// started is necessary but says nothing, because a heap that has shattered into a thousand
// single pages has exactly the total it began with.
void physicalSelfTest() {
  // Static rather than automatic. A Snapshot is kMaxRegions by kOrderCount counters, and two of
  // them are several times what InitialStack holds -- the overflow lands in whatever .bss follows
  // the stack, and surfaces much later as a fault on an unrelated processor. This runs once, from
  // the boot processor, before there is anything else to race with.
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
      // A machine too small for this order, which is not a failure. Give back what was taken and
      // stop climbing.
      for (size_t i = 0; i < taken; ++i) {
        freePage(blocks[i]);
      }

      break;
    }

    fillAndCheck(blocks, order);
    highest = order;

    // Out of order, so that a block is merged with its buddy from both directions.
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

  // A bounded request comes from below the bound, on a machine that has memory below it.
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

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Physical memory routines
 *   Desktop Kernel Core Component
 **********************************************************/
#include "memory_int.h"

#include <base/system/system.h>

#include <cstdio>

namespace desktop::kernel {

MemoryRegion Regions[kMaxRegions];
size_t RegionCount;
bool PageMagazinesEnabled;

// What the regions keep back for MemoryReserve. Four megabytes, which is a few slabs of the kernel
// heap and the odd page table -- enough for an out-of-memory kill to run every destructor a process
// holds -- and small enough to be noise on the smallest machine this boots on.
//
// Approximate by up to a magazine per processor. A page already cached in a magazine is handed out
// without consulting this, so ordinary allocation can dip below the line by what the magazines were
// holding when it was crossed. Refilling a magazine never draws on the reserve, so the dip is
// bounded by that and does not repeat.
constexpr uint64_t kReservedPages = 1024;

// One lock over every region rather than one each. Nothing holds two at once, so per-region locks
// would cost nothing and buy nothing either: these machines have one to three regions, and what
// keeps four processors off this lock is the per-processor magazine below, not the granularity.
static Spinlock regionLock;

MemoryRegion *findRegion(physaddr_t address) {
  auto pfn = address / kPageSize;

  // The table is sorted, so the scan stops at the first region past the address rather than
  // walking all of them. That is what makes an address in a hole cheap.
  for (size_t i = 0; i < RegionCount; ++i) {
    if (pfn < Regions[i].basePfn) {
      return nullptr;
    }

    if (pfn - Regions[i].basePfn < Regions[i].pages) {
      return &Regions[i];
    }
  }

  return nullptr;
}

bool isPhysicalMemory(physaddr_t address) { return findRegion(address) != nullptr; }

PageInfo *getPageInfo(physaddr_t address) {
  auto region = findRegion(address);
  return region ? &region->info[address / kPageSize - region->basePfn] : nullptr;
}

static FreeBlockLink *linkAt(const MemoryRegion &region, uint32_t index) {
  return static_cast<FreeBlockLink *>(
      physicalAddressToVirtual(region.base + uint64_t{index} * kPageSize));
}

static void pushBlock(MemoryRegion &region, uint32_t index, unsigned order) {
  auto link = linkAt(region, index);
  link->previous = kNoBlock;
  link->next = region.freeList[order];

  if (link->next != kNoBlock) {
    linkAt(region, link->next)->previous = index;
  }

  region.freeList[order] = index;
  ++region.freeBlocks[order];
}

static void unlinkBlock(MemoryRegion &region, uint32_t index, unsigned order) {
  auto link = linkAt(region, index);

  if (link->previous == kNoBlock) {
    region.freeList[order] = link->next;
  } else {
    linkAt(region, link->previous)->next = link->next;
  }

  if (link->next != kNoBlock) {
    linkAt(region, link->next)->previous = link->previous;
  }

  --region.freeBlocks[order];
}

// Writes a block's first page and every page behind it.
//
// The tails cost 2^order two-byte stores and are not optional. A buddy test reads the two bytes at
// an aligned index, and a page inside a block sits at plenty of aligned indices; left carrying
// what it said in a previous life, one of them would eventually read as a free block of the order
// being merged and a free would swallow memory that is in use.
static void markBlock(MemoryRegion &region, uint32_t index, unsigned order, PageState state) {
  region.info[index] = PageInfo{static_cast<uint8_t>(order), state};

  for (uint32_t i = 1; i < pagesInOrder(order); ++i) {
    region.info[index + i] = PageInfo{0, PageState::kTail};
  }
}

// Puts a run of available pages onto the free lists as the largest aligned blocks that fit in it,
// largest first -- the same shape the run would have coalesced into had it been freed a page at a
// time, so the first allocation has nothing left to merge.
//
// The alignment is measured on the page frame number and not on the offset into the region,
// because a region begins wherever the firmware said and 0x100000 is not aligned to anything the
// allocator cares about.
static void insertRun(MemoryRegion &region, uint32_t index, uint32_t count) {
  while (count) {
    auto pfn = region.basePfn + index;
    auto order = kMaxOrder;

    while (order && ((pfn & (pagesInOrder(order) - 1)) || (pagesInOrder(order) > count))) {
      --order;
    }

    markBlock(region, index, order, PageState::kFree);
    pushBlock(region, index, order);
    region.freePages += pagesInOrder(order);

    index += pagesInOrder(order);
    count -= pagesInOrder(order);
  }
}

void publishFreePages() {
  for (size_t i = 0; i < RegionCount; ++i) {
    auto &region = Regions[i];

    for (uint32_t page = 0; page < region.pages;) {
      if (region.info[page].state != PageState::kAvailable) {
        ++page;
        continue;
      }

      auto run = page;
      while ((run < region.pages) && (region.info[run].state == PageState::kAvailable)) {
        ++run;
      }

      insertRun(region, page, run - page);
      page = run;
    }
  }
}

// The whole of the locked work. Returns zero rather than throwing, so that a caller can try
// harder -- emptying the magazines -- before it gives up.
static physaddr_t takeBlock(unsigned order, physaddr_t limit, bool reserve) {
  Spinlock::Region lock(regionLock);

  // The last pages belong to whoever is giving memory back rather than to whoever asks for them
  // first. Refusing here is what turns a shortage into an out-of-memory kill while there is still
  // the memory to carry one out.
  if (!reserve && (freePageCount() < kReservedPages + pagesInOrder(order))) {
    return 0;
  }

  // Highest region first, so that low memory stays available for the requests that can only come
  // from there -- a device bounded at four gigabytes, and on a PC the 640 KB below the first hole,
  // which is the only memory a processor coming out of reset can address at all.
  for (auto i = RegionCount; i--;) {
    auto &region = Regions[i];

    // The bound is honoured a region at a time, which is exact because the regions were cut at the
    // only boundary anyone passes.
    if (region.base + uint64_t{region.pages} * kPageSize > limit) {
      continue;
    }

    for (auto available = order; available <= kMaxOrder; ++available) {
      if (region.freeList[available] == kNoBlock) {
        continue;
      }

      auto index = region.freeList[available];
      unlinkBlock(region, index, available);

      // Split down, keeping the lower half each time and giving the upper half back. Keeping the
      // lower half is what makes the address that comes out the address the block started at.
      while (available > order) {
        --available;
        auto buddy = index + pagesInOrder(available);
        markBlock(region, buddy, available, PageState::kFree);
        pushBlock(region, buddy, available);
      }

      markBlock(region, index, order, PageState::kInUse);
      region.freePages -= pagesInOrder(order);

      return region.base + uint64_t{index} * kPageSize;
    }
  }

  return 0;
}

// The other half of the locked work: everything freePage does once the address is known to be a
// page in a region. Separate so that a magazine can hand a page back without re-entering the fast
// path that put it there.
//
// The state is checked here and not by the caller, because a check outside the lock is two
// processors freeing the same page and both finding it in use.
static void releaseBlock(MemoryRegion &region, uint32_t index) {
  Spinlock::Region lock(regionLock);

  switch (region.info[index].state) {
  case PageState::kInUse:
    break;

  case PageState::kFree:
  case PageState::kMagazine:
    panic("A physical page was freed twice");

  case PageState::kTail:
    panic("A physical page was freed at an address inside a block rather than at its start");

  default:
    panic("A reserved physical page was freed");
  }

  auto order = static_cast<unsigned>(region.info[index].order);

  // Counted at the size the block arrived as, before the merge loop below rewrites the order.
  region.freePages += pagesInOrder(order);

  // Merge upwards for as long as the other half of the block this one was split out of is itself
  // free and unsplit. On page frame numbers, because the exclusive-or that names a buddy is only
  // an exclusive-or on the address: an offset into a region that starts at 0x100000 is not.
  auto pfn = region.basePfn + index;

  while (order < kMaxOrder) {
    auto buddyPfn = pfn ^ pagesInOrder(order);

    // Both ends. A region that does not begin on a largest-block boundary -- which on the PC is
    // every region -- has blocks whose buddy lies below its base.
    if ((buddyPfn < region.basePfn) || (buddyPfn - region.basePfn >= region.pages)) {
      break;
    }

    auto buddyIndex = static_cast<uint32_t>(buddyPfn - region.basePfn);
    if ((region.info[buddyIndex].state != PageState::kFree) ||
        (region.info[buddyIndex].order != order)) {
      break;
    }

    unlinkBlock(region, buddyIndex, order);

    // Whichever of the two is not the lower stops being a block at all. Left readable as a free
    // block at its old order, a later merge would join with something that no longer exists.
    if (buddyPfn < pfn) {
      region.info[index].state = PageState::kTail;
      pfn = buddyPfn;
      index = buddyIndex;
    } else {
      region.info[buddyIndex].state = PageState::kTail;
    }

    ++order;
  }

  markBlock(region, index, order, PageState::kFree);
  pushBlock(region, index, order);
}

// The two bytes describing a page known to be in a region, without the search.
static PageInfo &infoAt(MemoryRegion &region, physaddr_t address) {
  return region.info[address / kPageSize - region.basePfn];
}

// The magazine's state writes are not made under the allocator lock, and do not need to be. A page
// a magazine holds is never kFree, and kFree is the only thing the buddy test reads a neighbour's
// state for -- so the only reader that could see one of these stores is one that stops on it
// either way.
//
// Where the two locks do meet, the magazine's is taken first: refilling one goes on to take the
// allocator lock, and nothing goes the other way.

// Every processor's magazine back into the regions.
//
// Not an interprocessor interrupt, although one exists: an interrupt handler runs above dispatch
// level, and a handler that took a dispatch level lock would be raising to a level below the one
// it is already at, which the interrupt protection level panics on. Taking each magazine's own
// lock from the thread that ran out is what that lock is there for.
static void drainMagazines() {
  for (uint_fast32_t i = 0; i < NumProcessors; ++i) {
    auto processor = (*Processors)[i];
    Spinlock::Region lock(processor->pageMagazineLock);

    while (processor->pageMagazineCount) {
      auto page = processor->pageMagazine[--processor->pageMagazineCount];
      auto region = findRegion(page);
      infoAt(*region, page).state = PageState::kInUse;
      releaseBlock(*region, static_cast<uint32_t>(page / kPageSize - region->basePfn));
    }
  }
}

// Single unbounded pages only. A block with an address bound on it has to come from a region
// chosen for its address, and a page that has been through a magazine no longer says where it
// came from.
static physaddr_t takeCachedPage(bool reserve) {
  auto processor = currentPcb();

  {
    Spinlock::Region lock(processor->pageMagazineLock);

    // A whole batch under one acquisition of the allocator lock, and only once there is nothing
    // left to hand out -- refilling while the magazine still has pages would take the lock as
    // often as no magazine at all. A short batch is not a failure: what the regions have left is
    // what this processor gets, and running out entirely is what the drain below is for.
    if (!processor->pageMagazineCount) {
      for (unsigned i = 0; i < ProcessorControlBlock::kPageMagazineBatch; ++i) {
        // Never out of the reserve, whatever this caller is entitled to. A magazine is handed out
        // to whoever asks next, so a batch taken from the reserve would be the reserve spent on
        // ordinary allocation.
        auto page = takeBlock(0, kNoAddressLimit, false);
        if (!page) {
          break;
        }

        infoAt(*findRegion(page), page).state = PageState::kMagazine;
        processor->pageMagazine[processor->pageMagazineCount++] = page;
      }
    }

    if (processor->pageMagazineCount) {
      auto page = processor->pageMagazine[--processor->pageMagazineCount];
      infoAt(*findRegion(page), page).state = PageState::kInUse;
      return page;
    }
  }

  // The regions have nothing left, but the other processors are holding memory this one cannot
  // see. Empty them and ask once more before reporting a shortage.
  drainMagazines();
  return takeBlock(0, kNoAddressLimit, reserve);
}

// The other half. Returns whether the page was taken, so that a caller it refuses falls through to
// the regions -- and so that a page whose state is not what a page being freed should have falls
// through to the panic there rather than being cached a second time.
static bool cachePage(MemoryRegion &region, physaddr_t address) {
  auto processor = currentPcb();
  Spinlock::Region lock(processor->pageMagazineLock);

  auto &info = infoAt(region, address);
  if ((processor->pageMagazineCount == ProcessorControlBlock::kPageMagazineCapacity) ||
      (info.state != PageState::kInUse) || info.order) {
    return false;
  }

  info.state = PageState::kMagazine;
  processor->pageMagazine[processor->pageMagazineCount++] = address;
  return true;
}

physaddr_t allocatePages(unsigned order, bool zeroed, physaddr_t limit) {
  if (order > kMaxOrder) {
    panic("A physical allocation larger than the allocator's largest block was requested");
  }

  auto reserve = MemoryReserve::available();
  auto address = (order || (limit != kNoAddressLimit) || !PageMagazinesEnabled)
                     ? takeBlock(order, limit, reserve)
                     : takeCachedPage(reserve);

  if (!address) {
    throw OutOfMemoryException();
  }

  // Outside every lock. The block belongs to this caller before a byte of it is touched, so
  // nothing else is waiting on the four kilobytes -- or four megabytes -- this costs.
  if (zeroed) {
    memset(physicalAddressToVirtual(address), 0, bytesInOrder(order));
  }

  return address;
}

physaddr_t allocatePage(bool zeroed) { return allocatePages(0, zeroed, kNoAddressLimit); }

void freePage(physaddr_t address) {
  if (address % kPageSize) {
    panic("A physical address that is not page aligned was freed");
  }

  auto region = findRegion(address);
  if (!region) {
    panic("A physical address that is not memory was freed");
  }

  // A single page goes back to this processor rather than to the regions. Anything larger is
  // worth coalescing straight away, and a magazine holding four megabytes would be keeping it
  // from every other processor.
  //
  // cachePage refuses anything that is not a page this processor may take, which is what sends a
  // page freed twice to the panic below rather than into a magazine for the second time.
  if (PageMagazinesEnabled && cachePage(*region, address)) {
    return;
  }

  releaseBlock(*region, static_cast<uint32_t>(address / kPageSize - region->basePfn));
}

// Summed without regionLock, which is what every caller of these wants: a total is a number that
// was true a moment ago however it is read, and taking the allocator's lock to answer one would
// order a report against every allocation in the system.
//
// Pages parked in a processor's magazine count as allocated, because takeBlock spent them when it
// refilled. So free is understated by up to the magazine capacity per processor, which is the
// direction a shortage test wants to be wrong in.
uint64_t freePageCount() {
  uint64_t free = 0;
  for (size_t i = 0; i < RegionCount; ++i) {
    free += Regions[i].freePages;
  }

  return free;
}

uint64_t totalPageCount() {
  uint64_t total = 0;
  for (size_t i = 0; i < RegionCount; ++i) {
    total += Regions[i].pages;
  }

  return total;
}

static_assert(kOrderCount == desktop::kAllocatorOrderCount);

size_t regionInfo(desktop::SystemRegionInfo *into, size_t count) {
  size_t reported = 0;

  for (size_t i = 0; (i < RegionCount) && (reported < count); ++i) {
    auto &region = Regions[i];

    into[reported] = {};
    into[reported].base = region.base;
    into[reported].pages = region.pages;
    into[reported].freePages = region.freePages;
    into[reported].reservedPages = region.reservedPages;

    for (unsigned order = 0; order < kOrderCount; ++order) {
      into[reported].freeBlocks[order] = region.freeBlocks[order];
    }

    ++reported;
  }

  return reported;
}

uint64_t magazinePageCount() {
  uint64_t parked = 0;
  for (uint_fast32_t number = 0; number < NumProcessors; ++number) {
    if (auto *processor = pcb(static_cast<int>(number))) {
      parked += processor->pageMagazineCount;
    }
  }

  return parked;
}

void dumpPhysicalMemory() {
  uint64_t reserved = 0;
  for (size_t i = 0; i < RegionCount; ++i) {
    reserved += Regions[i].reservedPages;
  }

  auto free = freePageCount();
  auto total = totalPageCount();

  DbgPrintf("Physical memory: %lu MB free, %lu MB reserved, %lu MB total in %zu regions",
            free * kPageSize / 0x100000, reserved * kPageSize / 0x100000,
            total * kPageSize / 0x100000, RegionCount);

#ifdef DBG
  // Out of the same reader the system call answers from, so that the two cannot become two
  // accounts of one thing.
  desktop::SystemRegionInfo described[desktop::kMaxRegionInfoCount];
  auto described_count = regionInfo(described, desktop::kMaxRegionInfoCount);

  for (size_t i = 0; i < described_count; ++i) {
    const auto &region = described[i];

    // Built into one line rather than printed an order at a time, because DbgPrintf puts a file
    // and a line number in front of every call and eleven of those would bury the numbers.
    char blocks[256];
    size_t offset = 0;
    for (unsigned order = 0; (order < kOrderCount) && (offset < sizeof(blocks)); ++order) {
      auto written = snprintf(blocks + offset, sizeof(blocks) - offset, " %u:%u", order,
                              region.freeBlocks[order]);
      offset = std::min(offset + written, sizeof(blocks) - 1);
    }

    DbgPrintf("  Region %zu %012lx-%012lx, %lu MB free, blocks%s", i, region.base,
              region.base + region.pages * kPageSize, region.freePages * kPageSize / 0x100000,
              blocks);
  }
#endif
}
} // namespace desktop::kernel

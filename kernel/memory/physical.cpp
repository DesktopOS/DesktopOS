/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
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

// Pages held back for MemoryReserve: 4 MB, enough for a few kernel heap slabs and some page tables
// so an out-of-memory kill can run every destructor a process holds, and negligible on the smallest
// machine we boot.
//
// Approximate by up to one magazine per processor: pages already in a magazine are handed out
// without checking this, so ordinary allocation can dip below the line by what the magazines held
// when it was crossed. Refilling a magazine never uses the reserve, so the dip is bounded and does
// not repeat.
constexpr uint64_t kReservedPages = 1024;

// Free pages over the reserve a system call starts with where reclaiming can provide them: 2 MB,
// more than most calls take, and some for what other processors take while one runs.
constexpr uint64_t kRoomPages = 512;

// One lock for all regions. Nothing holds two, these machines have one to three regions, and
// contention is avoided by the per-processor magazines below, not by lock granularity.
static Spinlock regionLock{"physical regions"};

MemoryRegion *findRegion(physaddr_t address) {
  auto pfn = address / kPageSize;

  // The table is sorted, so the scan stops at the first region past the address. This keeps lookups
  // of addresses in holes cheap.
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

// Ranges outside the page database that physical pagesets may not cover (withholdFirmwareRange).
// Written only before user space starts, so containsKernelMemory reads them without a lock. A
// machine's firmware groups its runtime allocations into a few runs, and this leaves room for a
// fragmented map.
constexpr size_t kMaxWithheldRanges = 64;
static boot::MemoryRange Withheld[kMaxWithheldRanges];
static size_t WithheldCount;

bool boot::withholdFirmwareRange(physaddr_t address, size_t size) {
  if (WithheldCount == kMaxWithheldRanges) {
    return false;
  }

  DbgPrintf("Withholding firmware memory %lx-%lx", address, address + size);
  Withheld[WithheldCount++] = {address, size};
  return true;
}

bool containsKernelMemory(physaddr_t address, size_t size) {
  auto first = address / kPageSize;
  if (size > UINT64_MAX - address) {
    return true;
  }

  for (size_t i = 0; i < WithheldCount; ++i) {
    const auto &range = Withheld[i];
    if ((address < range.start + range.size) && (address + size > range.start)) {
      return true;
    }
  }

  auto end = (address + size + kPageSize - 1) / kPageSize;
  for (size_t i = 0; i < RegionCount; ++i) {
    const auto &region = Regions[i];
    auto from = (first > region.basePfn) ? first : region.basePfn;
    auto to = ((end < region.basePfn + region.pages) ? end : (region.basePfn + region.pages));
    for (auto pfn = from; pfn < to; ++pfn) {
      if (region.info[pfn - region.basePfn].state != PageState::kDevice) {
        return true;
      }
    }
  }

  return false;
}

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

// Marks a block's first page and every page behind it.
//
// Marking the tail pages (2^order two-byte stores) is required. The buddy test reads the entry at
// an aligned index, and pages inside a block sit at many aligned indices; a stale entry could
// eventually read as a free block of the order being merged, and a free would swallow memory in
// use.
static void markBlock(MemoryRegion &region, uint32_t index, unsigned order, PageState state) {
  region.info[index] = PageInfo{static_cast<uint8_t>(order), state};

  for (uint32_t i = 1; i < pagesInOrder(order); ++i) {
    region.info[index + i] = PageInfo{0, PageState::kTail};
  }
}

// Adds a run of available pages to the free lists as the largest aligned blocks that fit, largest
// first, which is the shape it would have coalesced into if freed a page at a time.
//
// Alignment is measured on the page frame number, not the offset into the region, since regions
// start wherever the firmware says (0x100000 is not aligned to any block size that matters).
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

// The locked part of allocation. Returns zero rather than throwing, so the caller can drain the
// magazines before giving up.
static physaddr_t takeFromRegions(unsigned order, physaddr_t limit, bool reserve) {
  Spinlock::Region lock(regionLock);

  // The last pages are reserved for code that frees memory. Refusing here turns a shortage into an
  // out-of-memory kill while there is still enough memory to carry it out.
  if (!reserve && (freePageCount() < kReservedPages + pagesInOrder(order))) {
    return 0;
  }

  // Highest region first, keeping low memory for requests that can only use it: devices limited to
  // 4 GB, and on a PC the 640 KB below the first hole, the only memory a processor coming out of
  // reset can address.
  for (auto i = RegionCount; i--;) {
    auto &region = Regions[i];

    // The limit is applied per region, which is exact because regions were split at the only
    // boundary anyone uses.
    if (region.base + uint64_t{region.pages} * kPageSize > limit) {
      continue;
    }

    for (auto available = order; available <= kMaxOrder; ++available) {
      if (region.freeList[available] == kNoBlock) {
        continue;
      }

      auto index = region.freeList[available];
      unlinkBlock(region, index, available);

      // Split down, keeping the lower half each time and freeing the upper half, so the returned
      // address is the block's start.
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

// Takes a block from the regions, the only place the free count falls. The reclaim sweep waits
// while memory is plentiful, so each take, and each refusal, checks whether to wake it.
static physaddr_t takeBlock(unsigned order, physaddr_t limit, bool reserve) {
  auto address = takeFromRegions(order, limit, reserve);
  if (roomWanted() && !RoomShort.load(std::memory_order_relaxed)) {
    RoomShort.store(true, std::memory_order_relaxed);
  }
  wakeReclaimIfShort();
  return address;
}

// The locked part of freePage, once the address is known to be in a region. Separate so a magazine
// can return a page without re-entering the fast path.
//
// The state is checked here, not by the caller, since a check outside the lock could let two
// processors free the same page.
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

  // Counted at the block's original size, before the merge loop changes the order.
  region.freePages += pagesInOrder(order);

  // Merge upward while the buddy is free and unsplit. Uses page frame numbers, because XOR finds a
  // buddy only on the address; an offset into a region starting at 0x100000 does not work.
  auto pfn = region.basePfn + index;

  while (order < kMaxOrder) {
    auto buddyPfn = pfn ^ pagesInOrder(order);

    // Check both ends. A region not starting on a largest-block boundary (every region on a PC) has
    // blocks whose buddy lies below its base.
    if ((buddyPfn < region.basePfn) || (buddyPfn - region.basePfn >= region.pages)) {
      break;
    }

    auto buddyIndex = static_cast<uint32_t>(buddyPfn - region.basePfn);
    if ((region.info[buddyIndex].state != PageState::kFree) ||
        (region.info[buddyIndex].order != order)) {
      break;
    }

    unlinkBlock(region, buddyIndex, order);

    // The higher of the two stops being a block. If it still read as a free block at its old order,
    // a later merge could join with it.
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

// The entry for a page known to be in a region, without searching.
static PageInfo &infoAt(MemoryRegion &region, physaddr_t address) {
  return region.info[address / kPageSize - region.basePfn];
}

// Magazine state writes are not made under the allocator lock and do not need to be. A page in a
// magazine is never kFree, and kFree is the only state the buddy test reads from a neighbour, so
// any reader that sees these stores stops either way.
//
// Where the two locks meet, the magazine's is taken first: refilling takes the allocator lock, and
// nothing goes the other way.

// Returns every processor's magazine to the regions.
//
// Not done by IPI: an interrupt handler runs above dispatch level, and taking a dispatch-level lock
// there would lower the level, which panics. Instead the thread that ran out takes each magazine's
// lock, which is what that lock is for.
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

// Single pages with no address limit only. A limited block must come from a region chosen by
// address, and a page from a magazine no longer records where it came from.
static physaddr_t takeCachedPage(bool reserve) {
  auto processor = currentPcb();

  {
    Spinlock::Region lock(processor->pageMagazineLock);

    // Refill a whole batch under one acquisition of the allocator lock, and only when empty
    // (refilling a partly full magazine would take the lock as often as having no magazine). A
    // short batch is fine: the processor gets whatever the regions have left, and the drain below
    // handles running out.
    if (!processor->pageMagazineCount) {
      for (unsigned i = 0; i < ProcessorControlBlock::kPageMagazineBatch; ++i) {
        // Never from the reserve, whatever the caller is entitled to: a magazine's pages go to
        // whoever asks next, so reserve pages in it would be spent on ordinary allocation.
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

  // The regions are empty, but other processors' magazines may hold pages. Drain them and try once
  // more before reporting a shortage.
  drainMagazines();
  return takeBlock(0, kNoAddressLimit, reserve);
}

// Returns a page to this processor's magazine. Returns false if refused, so the caller falls
// through to the regions, and so a page in the wrong state (such as a double free) reaches the
// panic there instead of being cached twice.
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

physaddr_t tryAllocatePages(unsigned order, bool zeroed, physaddr_t limit) {
  if (order > kMaxOrder) {
    panic("A physical allocation larger than the allocator's largest block was requested");
  }

  auto reserve = MemoryReserve::available();
  auto address = (order || (limit != kNoAddressLimit) || !PageMagazinesEnabled)
                     ? takeBlock(order, limit, reserve)
                     : takeCachedPage(reserve);

  // Outside every lock: the block belongs to the caller now, so nothing else waits on zeroing it.
  if (address && zeroed) {
    memset(physicalAddressToVirtual(address), 0, bytesInOrder(order));
  }

  return address;
}

physaddr_t allocatePages(unsigned order, bool zeroed, physaddr_t limit) {
  auto address = tryAllocatePages(order, zeroed, limit);
  if (!address) {
    // The exception is allocated too, and may need a slab. From the reserve, since without one it
    // comes from a pool of libc++abi's that holds a few at once, and the kernel ends when that is
    // full.
    MemoryReserve::Region reserve;
    throw OutOfMemoryException();
  }

  return address;
}

physaddr_t allocatePage(bool zeroed) { return allocatePages(0, zeroed, kNoAddressLimit); }

void splitPages(physaddr_t address, unsigned order) {
  // Each page becomes an allocated block of its own, as Linux's split_page makes them. Outside the
  // allocator's lock, as a magazine's stores are: the block is the caller's, and no page in it
  // reads as free, the only state the buddy test acts on.
  auto &region = *findRegion(address);
  auto index = static_cast<uint32_t>(address / kPageSize - region.basePfn);
  for (uint32_t i = 0; i < pagesInOrder(order); ++i) {
    markBlock(region, index + i, 0, PageState::kInUse);
  }
}

physaddr_t allocateSplitPages(unsigned order, bool zeroed, physaddr_t limit) {
  if (order > kMaxOrder) {
    panic("A physical allocation larger than the allocator's largest block was requested");
  }

  // Never from the reserve or the magazines: the caller only prefers a block, and asks for less
  // when there is none.
  auto address = takeBlock(order, limit, false);
  if (!address) {
    return 0;
  }

  splitPages(address, order);
  if (zeroed) {
    memset(physicalAddressToVirtual(address), 0, bytesInOrder(order));
  }

  return address;
}

void freePage(physaddr_t address) {
  if (address % kPageSize) {
    panic("A physical address that is not page aligned was freed");
  }

  auto region = findRegion(address);
  if (!region) {
    panic("A physical address that is not memory was freed");
  }

  // Single pages go to this processor's magazine. Larger blocks are coalesced immediately, since a
  // magazine holding 4 MB would keep it from every other processor.
  //
  // cachePage refuses pages this processor may not take, so a double free reaches the panic below
  // rather than being cached again.
  if (PageMagazinesEnabled && cachePage(*region, address)) {
    return;
  }

  releaseBlock(*region, static_cast<uint32_t>(address / kPageSize - region->basePfn));
}

// Summed without regionLock: a total is only ever approximately current, and taking the allocator
// lock to report one would serialize reporting against every allocation.
//
// Pages in magazines count as allocated, since takeBlock took them when refilling. So free memory
// is understated by up to a magazine per processor, which is the safe direction for a shortage
// check.
uint64_t freePageCount() {
  uint64_t free = 0;
  for (size_t i = 0; i < RegionCount; ++i) {
    free += Regions[i].freePages;
  }

  return free;
}

uint64_t roomWanted() {
  auto free = freePageCount();
  return (free < kReservedPages + kRoomPages) ? kReservedPages + kRoomPages - free : 0;
}

uint64_t totalPageCount() {
  uint64_t total = 0;
  for (size_t i = 0; i < RegionCount; ++i) {
    total += Regions[i].pages;
  }

  return total;
}

uint64_t reservedPageCount() {
  uint64_t reserved = 0;
  for (size_t i = 0; i < RegionCount; ++i) {
    reserved += Regions[i].reservedPages;
  }

  return reserved;
}

static_assert(kOrderCount == desktop::kAllocatorOrderCount);

size_t physicalRanges(PhysicalRange *into, size_t capacity) {
  for (size_t i = 0; (i < RegionCount) && (i < capacity); ++i) {
    into[i] = {Regions[i].base, uint64_t{Regions[i].pages} * kPageSize};
  }

  return RegionCount;
}

// Under the allocator lock, unlike the totals above: the free count and the free blocks change
// together only under it, so a copy made while a processor allocates or frees can disagree with
// itself by whatever that processor took, such as a magazine's batch.
size_t regionInfo(desktop::SystemRegionInfo *into, size_t count) {
  Spinlock::Region lock(regionLock);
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
  auto reserved = reservedPageCount();
  auto free = freePageCount();
  auto total = totalPageCount();

  DbgPrintf("Physical memory: %lu MB free, %lu MB reserved, %lu MB total in %zu regions",
            free * kPageSize / 0x100000, reserved * kPageSize / 0x100000,
            total * kPageSize / 0x100000, RegionCount);

#ifdef DBG
  // Uses the same data as the system call, so the two cannot disagree.
  desktop::SystemRegionInfo described[desktop::kMaxRegionInfoCount];
  auto described_count = regionInfo(described, desktop::kMaxRegionInfoCount);

  for (size_t i = 0; i < described_count; ++i) {
    const auto &region = described[i];

    // Built into one line, since DbgPrintf prefixes every call with a file and line, and eleven of
    // those would bury the numbers.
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

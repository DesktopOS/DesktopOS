/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Memory management initialization
 *   Desktop Kernel Core Component
 **********************************************************/
#include "memory_int.h"

#include <arch/boot.h>
#include <kernel/compress.h>
#include <kernel/heap.h>

namespace desktop::kernel::boot {

// How much physical address space the direct map reaches, in 1 GB pages: a level 3 table's worth.
static constexpr size_t kDirectMapGigabytes = 512;

// The physical address the direct map starts at: the gigabyte holding the lowest memory. Memory
// starts near zero on a PC, at 1 GB on QEMU's virt board and at 1 TB on an Apple M1 Pro, where a
// map from zero would reach none of it.
static physaddr_t DirectMapBase;

// The level 3 entry mapping the direct map's gigabyte `index`. DirectMap3 is the two tables behind
// the one or two level 4 slots the direct map spans, in order, and the direct map starts this many
// gigabytes into the first (kernel/layout.md).
static Pte &directMapEntry(size_t index) {
  return DirectMap3[((Layout.directMap / kLargePageSize) % 512) + index];
}

// Physical addresses at which ranges are split into separate regions.
//
// 4 GB, so a request limited below it (as for a 32-bit DMA device) selects a region instead of
// searching inside one. The split costs nothing: the allocator's largest block is 4 MB and
// self-aligned, so no block can straddle a boundary this coarse. A 16 MB split for ISA DMA would
// be equally free if something needs it.
static constexpr physaddr_t kRegionBoundaries[] = {0x100000000};

// Level 2 tables for gigabytes a region only partly covers: at most two per run of memory (its
// first and last gigabyte), and a machine typically has one run below the 32-bit hole and one
// above. Statically allocated because this runs before there is an allocator.
static constexpr size_t kPartialGigabytes = 8;
// constinit for the same reason as Initial4: these are written while the direct map is built, and a
// dynamic initializer would run later from .init_array and wipe a live page table.
alignas(kPageSize) constinit static Pte DirectMap2[kPartialGigabytes][512] = {};
constinit static size_t PartialGigabytesUsed = 0;

// What memory already holds, named before there is a page database to mark it in: what the boot
// loader placed there and the firmware reserved. A machine names a few of its own beside the ranges
// its firmware lists.
struct Claim {
  physaddr_t start;
  physaddr_t end;
  PageState state;
};
static constexpr size_t kMaxClaims = kMaxMemoryRanges + 64;
static Claim Claims[kMaxClaims];
static size_t ClaimCount = 0;

static void reservePages(physaddr_t address, size_t size, PageState state);

// Whether any region covers all of [start, end).
static bool regionsCover(physaddr_t start, physaddr_t end) {
  for (size_t which = 0; which < RegionCount; ++which) {
    auto &region = Regions[which];
    auto limit = region.base + uint64_t{region.pages} * kPageSize;
    if ((region.base <= start) && (limit >= end)) {
      return true;
    }
  }

  return false;
}

// Whether any region reaches into [start, end).
static bool regionsTouch(physaddr_t start, physaddr_t end) {
  for (size_t which = 0; which < RegionCount; ++which) {
    auto &region = Regions[which];
    auto limit = region.base + uint64_t{region.pages} * kPageSize;
    if ((region.base < end) && (limit > start)) {
      return true;
    }
  }

  return false;
}

// Builds the global, non-executable direct map from the regions, which must already exist. A
// gigabyte no region touches is left unmapped, one fully covered is a single entry, and one
// containing a boundary between RAM and something else gets a level 2 table so the mapping stops
// where memory does.
//
// This keeps the direct map out of the 32-bit MMIO hole. Mapping straight to the top of RAM would
// put a writable, write-back mapping over the local APIC, I/O APIC and firmware framebuffer, which
// their owners also map uncached or write-combining. Two mappings of one page with different cache
// types are architecturally undefined; syscall/vmar.cpp enforces the same rule for user mappings.
//
// A 2 MB page is mapped if a region touches it at all, since every page the database hands out
// must be reachable through physicalAddressToVirtual and region edges are only page aligned. So an
// alias of up to 2 MB can remain at each end of a run of memory. Removing it entirely would need
// level 1 tables.
static void initializeDirectMap() {
  for (size_t i = 0; i < kDirectMapGigabytes; ++i) {
    auto start = DirectMapBase + i * kLargePageSize;
    auto end = start + kLargePageSize;

    if (!regionsTouch(start, end)) {
      continue;
    }

    if (regionsCover(start, end)) {
      directMapEntry(i).update(Pte::largePage(start, MemoryPermissions::kReadWrite).global(true));
      continue;
    }

    if (PartialGigabytesUsed == kPartialGigabytes) {
      DbgPrintf("More partial gigabytes than the direct map has tables for; mapping %lx whole",
                start);
      directMapEntry(i).update(Pte::largePage(start, MemoryPermissions::kReadWrite).global(true));
      continue;
    }

    auto *table = DirectMap2[PartialGigabytesUsed++];
    for (size_t at = 0; at < 512; ++at) {
      auto page = start + at * kMediumPageSize;
      if (regionsTouch(page, page + kMediumPageSize)) {
        table[at] = Pte::mediumPage(page, MemoryPermissions::kReadWrite).global(true);
      }
    }

    directMapEntry(i).update(Pte(Pte::Type::kPhysical, boot::virtualAddressToPhysical(table),
                                 MemoryPermissions::kReadWrite));
  }

  invalidateTlb();

  // Verify that every page the database will hand out is reachable through the new map. Stopping at
  // region edges can get this wrong silently, with the first symptom a fault far from here. Reading
  // the first and last page of each region makes a gap fault at this line instead.
  for (size_t which = 0; which < RegionCount; ++which) {
    auto &region = Regions[which];
    auto last = region.base + (uint64_t{region.pages} - 1) * kPageSize;
    *static_cast<volatile const uint8_t *>(physicalAddressToVirtual(region.base));
    *static_cast<volatile const uint8_t *>(physicalAddressToVirtual(last));
  }
}

// Converts the boot ranges into what the allocator needs: page aligned, sorted and disjoint.
//
// Runs before there is a direct map for metadata, so it touches only the caller's array and this
// one.
static size_t normalizeRanges(const MemoryRange *ranges, size_t count, MemoryRange *normalized) {
  size_t result = 0;

  for (size_t i = 0; i < count; ++i) {
    auto start = alignUp(ranges[i].start, kPageSize);
    auto end = alignDown(ranges[i].start + ranges[i].size, kPageSize);

    // Rounding inward excludes partially available pages from the database, which is the safe
    // direction.
    if (end <= start) {
      continue;
    }

    if (result == kMaxRegions) {
      panic("The memory map provided by the boot loader has more ranges than this kernel expects");
    }

    // Insertion sort, since there is no allocator yet and there are only a few ranges.
    size_t at = result++;
    while (at && (normalized[at - 1].start > start)) {
      normalized[at] = normalized[at - 1];
      --at;
    }

    normalized[at] = MemoryRange{start, end - start};
  }

  // Merge touching ranges. A run split in two would never coalesce across the seam.
  size_t merged = 0;
  for (size_t i = 0; i < result; ++i) {
    if (merged &&
        (normalized[i].start <= normalized[merged - 1].start + normalized[merged - 1].size)) {
      auto end = std::max(normalized[merged - 1].start + normalized[merged - 1].size,
                          normalized[i].start + normalized[i].size);
      normalized[merged - 1].size = end - normalized[merged - 1].start;
      continue;
    }

    normalized[merged++] = normalized[i];
  }

  return merged;
}

// Chooses where the direct map starts from the normalized ranges, and removes what it does not
// reach, or a compressed page's handle could not name: a machine with more memory than that should
// boot on what it can reach rather than refuse to start. Returns how many ranges are left.
static size_t placeDirectMap(MemoryRange *ranges, size_t count) {
  if (!count) {
    return 0;
  }

  DirectMapBase = alignDown(ranges[0].start, kLargePageSize);
  Layout.directMapOffset = Layout.directMap - DirectMapBase;

  auto limit = std::min(DirectMapBase + kDirectMapGigabytes * kLargePageSize,
                        alignDown(kCompressedAddressLimit, kLargePageSize));
  while (count && (ranges[count - 1].start + ranges[count - 1].size > limit)) {
    auto &last = ranges[count - 1];
    auto beyond = last.start + last.size - std::max(last.start, limit);
    DbgPrintf("Ignoring %lu MB of physical memory above the direct map", beyond / 0x100000);
    last.size -= beyond;
    if (last.size) {
      break;
    }
    --count;
  }

  return count;
}

// Splits the normalized ranges at the region boundaries, in place. Sorted input stays sorted, since
// a range only splits where it is.
static size_t splitRanges(MemoryRange *ranges, size_t count) {
  for (auto boundary : kRegionBoundaries) {
    for (size_t i = 0; i < count; ++i) {
      if ((ranges[i].start >= boundary) || (ranges[i].start + ranges[i].size <= boundary)) {
        continue;
      }

      if (count == kMaxRegions) {
        panic("The memory map provided by the boot loader has more ranges than this kernel "
              "expects");
      }

      for (auto move = count; move > i + 1; --move) {
        ranges[move] = ranges[move - 1];
      }

      ++count;
      ranges[i + 1] = MemoryRange{boundary, ranges[i].start + ranges[i].size - boundary};
      ranges[i].size = boundary - ranges[i].start;
    }
  }

  return count;
}

// The highest place for `size` bytes in [start, end) that no claim reaches into, or `end` if there
// is none.
static physaddr_t clearOfClaims(physaddr_t start, physaddr_t end, uint64_t size) {
  for (auto limit = end; (limit > start) && (limit - start >= size);) {
    auto place = limit - size;
    auto lowest = limit;
    for (size_t i = 0; i < ClaimCount; ++i) {
      if ((Claims[i].start < limit) && (Claims[i].end > place)) {
        lowest = std::min(lowest, Claims[i].start);
      }
    }

    if (lowest == limit) {
      return place;
    }
    limit = lowest;
  }

  return end;
}

// Places each region's page database (two bytes per page).
//
// As high as it fits in the region it describes, so a machine with several banks does not put all
// its metadata in one, and each array lives in the memory it describes. A region with no room for
// its own, because it is only a page or two or what is already in it fills it, borrows space from
// the region with the most left.
//
// Carving out the array does not change the region's page count. The array describes the whole
// region, including itself, so there is no fixed point to iterate toward.
static void placeRegionMetadata() {
  // Static rather than on the stack, as in initializePageDatabase: three arrays of kMaxRegions
  // entries exceed InitialStack. Boot is single-threaded and runs this once.
  static physaddr_t cursor[kMaxRegions];
  for (size_t i = 0; i < RegionCount; ++i) {
    cursor[i] = Regions[i].base + uint64_t{Regions[i].pages} * kPageSize;
  }

  static size_t fallbacks[kMaxRegions];
  size_t fallbackCount = 0;

  // Regions that can hold their own metadata first, so a region that falls back cannot take space
  // another region needs.
  for (size_t i = 0; i < RegionCount; ++i) {
    auto pages = static_cast<uint32_t>(
        alignUp(uint64_t{Regions[i].pages} * sizeof(PageInfo), kPageSize) / kPageSize);

    Regions[i].metadataPages = pages;
    auto place = clearOfClaims(Regions[i].base, cursor[i], uint64_t{pages} * kPageSize);
    if ((pages < Regions[i].pages) && (place != cursor[i])) {
      cursor[i] = Regions[i].metadataBase = place;
    } else {
      fallbacks[fallbackCount++] = i;
    }
  }

  for (size_t f = 0; f < fallbackCount; ++f) {
    auto &region = Regions[fallbacks[f]];
    auto bytes = uint64_t{region.metadataPages} * kPageSize;

    size_t host = RegionCount;
    for (size_t i = 0; i < RegionCount; ++i) {
      auto room = cursor[i] - Regions[i].base;
      if ((clearOfClaims(Regions[i].base, cursor[i], bytes) != cursor[i]) &&
          ((host == RegionCount) || (room > cursor[host] - Regions[host].base))) {
        host = i;
      }
    }

    if (host == RegionCount) {
      panic("There is not enough memory to describe the memory there is");
    }

    cursor[host] = clearOfClaims(Regions[host].base, cursor[host], bytes);
    region.metadataBase = cursor[host];
  }

  for (size_t i = 0; i < RegionCount; ++i) {
    Regions[i].info = static_cast<PageInfo *>(physicalAddressToVirtual(Regions[i].metadataBase));
  }
}

void initializePageDatabase(const MemoryRange *ranges, size_t count) {
  // Static rather than on the stack: kMaxRegions entries of this are several kilobytes, and
  // InitialStack is twelve. Boot is single-threaded and runs this once.
  static MemoryRange normalized[kMaxRegions];
  auto regions = normalizeRanges(ranges, count, normalized);
  regions = placeDirectMap(normalized, regions);
  regions = splitRanges(normalized, regions);
  if (!regions) {
    panic("The memory map provided by the boot loader describes no memory");
  }

  for (size_t i = 0; i < regions; ++i) {
    Regions[i].base = normalized[i].start;
    Regions[i].basePfn = normalized[i].start / kPageSize;
    Regions[i].pages = static_cast<uint32_t>(normalized[i].size / kPageSize);
  }

  RegionCount = regions;

  // Everything below writes through the direct map, so build it first. It is built from the
  // regions, which is why RegionCount is set above.
  initializeDirectMap();
  placeRegionMetadata();

  // Mark every page available, then take the metadata arrays back out. Two passes, because an array
  // for a region too small to hold it lives in another region whose own array must be initialized
  // first.
  for (size_t i = 0; i < RegionCount; ++i) {
    auto &region = Regions[i];

    for (uint32_t page = 0; page < region.pages; ++page) {
      region.info[page] = PageInfo{0, PageState::kAvailable};
    }

    region.freePages = 0;
    region.reservedPages = 0;

    for (unsigned order = 0; order < kOrderCount; ++order) {
      region.freeList[order] = kNoBlock;
      region.freeBlocks[order] = 0;
    }
  }

  for (size_t i = 0; i < RegionCount; ++i) {
    markPageRangeInUse(Regions[i].metadataBase, uint64_t{Regions[i].metadataPages} * kPageSize);

    DbgPrintf("Region %zu: %012lx-%012lx (%lu MB), %u pages of database at %012lx", i,
              Regions[i].base, Regions[i].base + uint64_t{Regions[i].pages} * kPageSize,
              uint64_t{Regions[i].pages} * kPageSize / 0x100000, Regions[i].metadataPages,
              Regions[i].metadataBase);
  }

  for (size_t i = 0; i < ClaimCount; ++i) {
    reservePages(Claims[i].start, Claims[i].end - Claims[i].start, Claims[i].state);
  }
}

// Using the program headers rather than linker symbols: they agree, but initializeMemory maps from
// the headers, so using one source keeps them consistent. A header's own p_paddr is where the image
// was linked to be loaded, which on aarch64 is not where it was.
void reserveKernelImage() {
  for (ElfW(Half) i = 0; i < KernelExecutable.ehdr()->e_phnum; ++i) {
    auto phdr = KernelExecutable.phdr(i);
    if (phdr->p_type == PT_LOAD) {
      auto physical = virtualAddressToPhysical(phdr->p_vaddr + Layout.slide);
      if (physical % kPageSize) {
        panic("The Desktop kernel is corrupt");
      }

      markPageRangeInUse(physical, phdr->p_memsz);
    }
  }
}

void mapPageRange(void *address, physaddr_t physical, size_t size, MemoryPermissions permissions,
                  MemoryCache cache) {
  auto pages = pagesInSpan(address, size);
  address = pageAlign(address);
  physical = pageAlign(physical);

  for (size_t i = 0; i < pages; ++i) {
    if (!reservePte(addPtr(address, i * kPageSize))) {
      throw OutOfMemoryException();
    }
    mapPage(addPtr(address, i * kPageSize), physical + i * kPageSize, permissions, cache);
  }
}

void initializeMemory() {
  initializePool();

  // Reserve the page at physical address 0, so 0 can serve as an invalid physical address.
  //
  // Only if it exists: on boards whose RAM does not start at zero (every ARM board), no region
  // contains it.
  auto zero = getPageInfo(0);
  if (zero && (zero->state == PageState::kAvailable)) {
    markPageRangeInUse(0, kPageSize);
  }

  archReserveBootPages();

  publishFreePages();
  dumpPhysicalMemory();

#ifdef DBG
  // Before archPrepareKernelAddressSpace, the allocator's first user. Starting from an untouched
  // heap lets the test assert that every block count returns exactly to its starting value.
  physicalSelfTest();
#endif

  archPrepareKernelAddressSpace();

  // Map each kernel segment with small pages and the appropriate permissions, where boot moved the
  // image rather than where it was linked.
  for (ElfW(Half) i = 0; i < KernelExecutable.ehdr()->e_phnum; ++i) {
    auto phdr = KernelExecutable.phdr(i);
    if (phdr->p_type == PT_LOAD) {
      MemoryPermissions permissions;
      if ((phdr->p_flags & (PF_W | PF_X)) == PF_W) {
        permissions = MemoryPermissions::kReadWrite;
      } else if ((phdr->p_flags & (PF_W | PF_X)) == PF_X) {
        permissions = MemoryPermissions::kReadExecute;
      } else if ((phdr->p_flags & (PF_R | PF_W | PF_X)) == PF_R) {
        permissions = MemoryPermissions::kRead;
      } else if ((phdr->p_flags & (PF_R | PF_W | PF_X)) == 0) {
        continue;
      } else {
        panic("The Desktop kernel is corrupt");
      }

      auto address = phdr->p_vaddr + Layout.slide;
      mapPageRange(reinterpret_cast<void *>(address), virtualAddressToPhysical(address),
                   phdr->p_memsz, permissions);
    }
  }

  // The page database needs no mapping of its own: it lives in the direct map, which the new page
  // table inherits as a global mapping and which the switch below does not affect.

  machineMapEarlyDevices();
  archActivateKernelAddressSpace();

  dumpPoolMemory();

#ifdef DBG
  // After archActivateKernelAddressSpace, because reserveMapping builds page tables in the loaded
  // address space. The early device mappings above are already reservations, so the test compares
  // against its own snapshot rather than an empty pool.
  layoutSelfTest();
  poolSelfTest();
  heapSelfTest();
  rangeAllocatorSelfTest();

  // Last, because they rely on the heap and allocator tested above: a pageset is an object, a
  // contiguous one holds an allocator block, and the slot table describing its pages is made of
  // allocator pages.
  slotTableSelfTest();
  pagesetSelfTest();
  pagerSelfTest();

  // After the physical allocator (the store is made of its pages) and the heap, so a failure here
  // is not the first thing either is tested against.
  compressSelfTest();
  reclaimSelfTest();
#endif
}

// Marked reserved rather than in use, because nothing reserved at boot is ever freed (the kernel
// image, the trampoline, the boot archive). An accidental free of the kernel's own text then panics
// instead of corrupting memory.
static void reservePages(physaddr_t address, size_t size, PageState state) {
  // Mark every page the range touches, including partial pages.
  auto pages = pagesInSpan(address, size);
  address = pageAlign(address);

  if (!RegionCount) {
    if (ClaimCount == kMaxClaims) {
      panic("The boot loader reserved more ranges than this kernel expects");
    }

    Claims[ClaimCount++] = Claim{address, address + pages * kPageSize, state};
    return;
  }

  DbgPrintf("Reserving %lx-%lx%s", address, address + pages * kPageSize,
            (state == PageState::kDevice) ? " as a device" : "");

  for (size_t i = 0; i < pages; ++i) {
    auto page = address + i * kPageSize;
    auto region = findRegion(page);
    auto info = region ? &region->info[page / kPageSize - region->basePfn] : nullptr;

    // The page must be in the memory map and not already in another state. Already reserved is
    // fine, since the ranges boot withholds can overlap.
    if (!info || ((info->state != PageState::kAvailable) && (info->state != PageState::kReserved) &&
                  (info->state != PageState::kDevice))) {
      panic("The memory map provided by the boot loader is invalid");
    }

    // Where a device overlaps what the kernel keeps, the kernel's claim wins, so the overlap is not
    // open to programs.
    if (info->state != PageState::kAvailable) {
      if (state == PageState::kReserved) {
        info->state = state;
      }
      continue;
    }

    info->state = state;
    ++region->reservedPages;
  }
}

void markPageRangeInUse(physaddr_t address, size_t size) {
  reservePages(address, size, PageState::kReserved);
}

void markDevicePages(physaddr_t address, size_t size) {
  reservePages(address, size, PageState::kDevice);
}

} // namespace desktop::kernel::boot

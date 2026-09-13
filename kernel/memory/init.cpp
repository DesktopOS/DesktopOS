/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Memory management initialization
 *   Desktop Kernel Core Component
 **********************************************************/
#include "memory_int.h"

#include <arch/boot.h>
#include <kernel/heap.h>

namespace desktop::kernel::boot {

// How much of physical memory the direct map can name: one level 3 table of one gigabyte pages.
static constexpr physaddr_t kDirectMapLimit = countof(DirectMap3) * kLargePageSize;

// Where a range is cut into separate regions.
//
// Four gigabytes, so that a request bounded below it -- which is what a device that addresses
// thirty-two bits will want -- is a choice of region rather than a search inside one. The cut is
// free: the largest block the allocator forms is four megabytes and is aligned to itself, so no
// block it could ever build straddles a boundary this coarse. A cut at sixteen megabytes for ISA
// would be free for the same reason, and is one entry away when something needs it.
static constexpr physaddr_t kRegionBoundaries[] = {0x100000000};

// Level 2 tables for the gigabytes a region only partly covers. Two per run of memory at most, its
// first gigabyte and its last, and a machine needs one run below the 32-bit hole and one above it.
// Statically allocated because this runs before there is anything to allocate from.
static constexpr size_t kPartialGigabytes = 8;
// constinit for the same reason Initial4 is: these are written while the direct map is being built,
// and a dynamic initializer would run afterwards from .init_array and wipe a live page table.
alignas(kPageSize) constinit static Pte DirectMap2[kPartialGigabytes][512] = {};
constinit static size_t PartialGigabytesUsed = 0;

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

// Builds the global, non-executable direct map over the regions, which have to be built already: a
// gigabyte no region touches is left unmapped, a gigabyte one covers entirely is one entry, and a
// gigabyte holding the boundary between RAM and whatever is beside it gets a level 2 table so that
// the mapping stops where the memory does.
//
// What that is worth is that the direct map no longer blankets the 32-bit MMIO hole. Mapping
// straight through to the top of RAM put a writable, write-back gigabyte over the whole of it --
// the local APIC, the I/O APIC and the firmware framebuffer included, each of which is also mapped
// with an uncached or write-combining attribute by the code that owns it. Two views of one page
// with two cache types is architecturally undefined; see the same rule enforced for user mappings
// in syscall/vmar.cpp. With 512 MiB there was one entry and the question never arose.
//
// A 2 MiB page is mapped if a region reaches into it at all, rather than only if a region covers
// it: every page the database hands out has to be reachable through physicalAddressToVirtual, and
// a region edge is page aligned rather than 2 MiB aligned. So an alias can still survive at the
// two ends of a run of memory. It is bounded by 2 MiB there instead of by a gigabyte, and ending it
// entirely needs level 1 tables and the same argument one level further down.
static void initializeDirectMap() {
  for (size_t i = 0; i < countof(DirectMap3); ++i) {
    auto start = i * kLargePageSize;
    auto end = start + kLargePageSize;

    if (!regionsTouch(start, end)) {
      continue;
    }

    if (regionsCover(start, end)) {
      DirectMap3[i].update(Pte::largePage(start, MemoryPermissions::kReadWrite).global(true));
      continue;
    }

    if (PartialGigabytesUsed == kPartialGigabytes) {
      DbgPrintf("More partial gigabytes than the direct map has tables for; mapping %lu whole", i);
      DirectMap3[i].update(Pte::largePage(start, MemoryPermissions::kReadWrite).global(true));
      continue;
    }

    auto *table = DirectMap2[PartialGigabytesUsed++];
    for (size_t at = 0; at < 512; ++at) {
      auto page = start + at * kMediumPageSize;
      if (regionsTouch(page, page + kMediumPageSize)) {
        table[at] = Pte::mediumPage(page, MemoryPermissions::kReadWrite).global(true);
      }
    }

    DirectMap3[i].update(Pte(Pte::Type::kPhysical, boot::virtualAddressToPhysical(table),
                             MemoryPermissions::kReadWrite));
  }

  invalidateTlb();

  // Every page the database will hand out has to be reachable through the map just built. Mapping
  // whole gigabytes could not get this wrong; stopping at the edge of a region can, and would do it
  // silently -- the first symptom otherwise is a fault on a page the allocator believes in, a long
  // way from here. Two reads per region, through the map, so a gap faults at the line that made it.
  for (size_t which = 0; which < RegionCount; ++which) {
    auto &region = Regions[which];
    auto last = region.base + (uint64_t{region.pages} - 1) * kPageSize;
    *static_cast<volatile const uint8_t *>(physicalAddressToVirtual(region.base));
    *static_cast<volatile const uint8_t *>(physicalAddressToVirtual(last));
  }
}

// The ranges as the allocator needs them: page aligned, sorted, disjoint, with anything the direct
// map cannot reach cut off and anything a region boundary crosses cut in two.
//
// Everything here runs before there is a direct map to write metadata through, so it touches
// nothing but the caller's array and this one.
static size_t normalizeRanges(const MemoryRange *ranges, size_t count, MemoryRange *normalized) {
  size_t result = 0;

  for (size_t i = 0; i < count; ++i) {
    auto start = alignUp(ranges[i].start, kPageSize);
    auto end = alignDown(ranges[i].start + ranges[i].size, kPageSize);

    // Rounding inwards leaves a page that is partly available and partly not out of the database
    // altogether, which is what the old markPageRangeFree did and is the safe direction.
    if (end <= start) {
      continue;
    }

    // A machine with more memory than the direct map can name should boot on the memory the
    // kernel can reach rather than refuse to start.
    if (start >= kDirectMapLimit) {
      continue;
    }

    if (end > kDirectMapLimit) {
      DbgPrintf("Ignoring %lu MB of physical memory above the direct map",
                (end - kDirectMapLimit) / 0x100000);
      end = kDirectMapLimit;
    }

    if (result == kMaxRegions) {
      panic("The memory map provided by the boot loader has more ranges than this kernel expects");
    }

    // Insertion sort, because there is no allocator yet and there never are many.
    size_t at = result++;
    while (at && (normalized[at - 1].start > start)) {
      normalized[at] = normalized[at - 1];
      --at;
    }

    normalized[at] = MemoryRange{start, end - start};
  }

  // Ranges that touch describe one run of memory, and a run split in two would refuse to coalesce
  // across the seam for the rest of the system's life.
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

// Cuts the normalized ranges at the region boundaries, in place. Sorted input stays sorted,
// because a range only ever becomes two ranges in the same place.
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

// Where each region's two bytes a page live.
//
// At the top of the region they describe, so that a machine with several banks does not pile all
// of its metadata into one of them, and so that the array is inside the memory whose existence
// justifies it. A region has to be smaller than its own metadata -- two pages or fewer -- before
// this fails, and one that is borrows the room from whichever region has the most left.
//
// Carving does not change a region's page count. The array covers the whole region including
// itself, which is what keeps this from being a fixed point to iterate towards.
static void placeRegionMetadata() {
  // Static rather than automatic, as in initializePageDatabase and for the same reason: three
  // arrays of kMaxRegions entries are more than InitialStack holds. Boot is single threaded and
  // runs this once.
  static physaddr_t cursor[kMaxRegions];
  for (size_t i = 0; i < RegionCount; ++i) {
    cursor[i] = Regions[i].base + uint64_t{Regions[i].pages} * kPageSize;
  }

  static size_t fallbacks[kMaxRegions];
  size_t fallbackCount = 0;

  // Self-hosted first, so that a region falling back cannot take the room another region was
  // always going to need.
  for (size_t i = 0; i < RegionCount; ++i) {
    auto pages = static_cast<uint32_t>(
        alignUp(uint64_t{Regions[i].pages} * sizeof(PageInfo), kPageSize) / kPageSize);

    if (pages < Regions[i].pages) {
      cursor[i] -= uint64_t{pages} * kPageSize;
      Regions[i].metadataBase = cursor[i];
      Regions[i].metadataPages = pages;
    } else {
      Regions[i].metadataPages = pages;
      fallbacks[fallbackCount++] = i;
    }
  }

  for (size_t f = 0; f < fallbackCount; ++f) {
    auto &region = Regions[fallbacks[f]];
    auto bytes = uint64_t{region.metadataPages} * kPageSize;

    size_t host = RegionCount;
    for (size_t i = 0; i < RegionCount; ++i) {
      auto room = cursor[i] - Regions[i].base;
      if ((room >= bytes) &&
          ((host == RegionCount) || (room > cursor[host] - Regions[host].base))) {
        host = i;
      }
    }

    if (host == RegionCount) {
      panic("There is not enough memory to describe the memory there is");
    }

    cursor[host] -= bytes;
    region.metadataBase = cursor[host];
  }

  for (size_t i = 0; i < RegionCount; ++i) {
    Regions[i].info = static_cast<PageInfo *>(physicalAddressToVirtual(Regions[i].metadataBase));
  }
}

void initializePageDatabase(const MemoryRange *ranges, size_t count) {
  // Static rather than automatic: kMaxRegions entries of this is several kilobytes, and
  // InitialStack is twelve. Boot is single threaded and runs this once.
  static MemoryRange normalized[kMaxRegions];
  auto regions = normalizeRanges(ranges, count, normalized);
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

  // Everything below writes through the direct map, so it has to exist first. It is built out of
  // the regions, which is why RegionCount is set above rather than after.
  initializeDirectMap();
  placeRegionMetadata();

  // Every page available, then the metadata arrays taken back out. Two passes, because an array
  // belonging to a region too small to hold it lives in another region whose own array has to be
  // initialized before anything is written into it.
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
}

void mapPageRange(void *address, physaddr_t physical, size_t size, MemoryPermissions permissions,
                  MemoryCache cache) {
  auto pages = pagesInSpan(address, size);
  address = pageAlign(address);
  physical = pageAlign(physical);

  for (size_t i = 0; i < pages; ++i) {
    reservePte(addPtr(address, i * kPageSize));
    mapPage(addPtr(address, i * kPageSize), physical + i * kPageSize, permissions, cache);
  }
}

void initializeMemory() {
  initializePool();

  // Mark the page at address 0 as reserved, so that 0 can be used as an invalid physical address.
  //
  // Only if it is available to begin with. On a board whose RAM does not start at zero -- which is
  // every ARM board -- there is no region containing it, and getPageInfo says so.
  auto zero = getPageInfo(0);
  if (zero && (zero->state == PageState::kAvailable)) {
    markPageRangeInUse(0, kPageSize);
  }

  archReserveBootPages();

  publishFreePages();
  dumpPhysicalMemory();

#ifdef DBG
  // Before archPrepareKernelAddressSpace, which is the first caller the allocator has. Starting
  // from a heap nothing has touched is what lets the test assert that every block count comes back
  // exactly as it was.
  physicalSelfTest();
#endif

  archPrepareKernelAddressSpace();

  // Iterate through the kernel segments and map the ranges with small pages and appropriate
  // permissions.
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

      mapPageRange(reinterpret_cast<void *>(phdr->p_vaddr), phdr->p_paddr, phdr->p_memsz,
                   permissions);
    }
  }

  // The page database needs no mapping of its own. It lives in the direct map,
  // which the new page table inherits along with everything else global, and
  // which the switch below does not disturb.

  machineMapEarlyDevices();
  archActivateKernelAddressSpace();

  dumpPoolMemory();

#ifdef DBG
  // After archActivateKernelAddressSpace and not before it, because reserveMapping builds page
  // tables in whichever address space is loaded. Unlike the physical test this one cannot assume it
  // is starting from nothing -- the early device mappings above are already reservations -- so it
  // compares against a snapshot of its own rather than against empty.
  poolSelfTest();
  heapSelfTest();

  // Last, because it is the only one of these built on the heap the two above have just finished
  // proving: a pageset is an object, and a contiguous one holds a block of the allocator the
  // physical test has already been over.
  pagesetSelfTest();
  pagerSelfTest();

  // After the physical allocator, whose pages the store is made of, and after the heap, since a
  // failure here should not be the first thing either of those is asked to survive.
  compressSelfTest();
#endif
}

// Reserved rather than in use, despite the name, because nothing reserved at boot is ever given
// back: not the kernel image, not the trampoline, not the boot archive, whose pageset has no
// destructor. Saying so in the page state is what turns an accidental free of the kernel's own
// text into a panic instead of a corruption.
void markPageRangeInUse(physaddr_t address, size_t size) {
  // Ensure that the entirety of the pages involved are marked, even if the specified range
  // contains partial pages.
  auto pages = pagesInSpan(address, size);
  address = pageAlign(address);

  DbgPrintf("Reserving %lx-%lx", address, address + pages * kPageSize);

  for (size_t i = 0; i < pages; ++i) {
    auto page = address + i * kPageSize;
    auto region = findRegion(page);
    auto info = region ? &region->info[page / kPageSize - region->basePfn] : nullptr;

    // The page must exist in the memory map, and it must not already be doing something else. A
    // page that is reserved already is not something else: the ranges boot withholds overlap by
    // nature -- GRUB places the multiboot structure in the page the kernel's bss ends in -- and
    // reserving one twice says the same thing about it both times.
    if (!info ||
        ((info->state != PageState::kAvailable) && (info->state != PageState::kReserved))) {
      panic("The memory map provided by the boot loader is invalid");
    }

    if (info->state == PageState::kReserved) {
      continue;
    }

    info->state = PageState::kReserved;
    ++region->reservedPages;
  }
}

} // namespace desktop::kernel::boot

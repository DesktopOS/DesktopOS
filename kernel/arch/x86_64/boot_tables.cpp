/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Boot page tables
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/boot.h>
#include <arch/pte.h>
#include <array>
#include <kernel/boot.h>
#include <kernel/memory.h>

namespace desktop::kernel::boot {

// The application processor trampoline. Processors leaving INIT-SIPI start in real mode and can
// only address the first megabyte, so it is below 1 MB, at the address startup.S was assembled
// for.
void *StartApCode = reinterpret_cast<void *>(0x8000);
ApStartupData *StartApData = reinterpret_cast<ApStartupData *>(0x9000);

// Initial L3 table: entry 0 identity-maps the first gigabyte, where boot.S runs; entry 510 maps it
// at kLinkMappingBase, where the image is linked and placeKernel runs. Both are global and
// executable; only the kernel alias is writable. std::array permits sparse initialization with C++.
// Pte operations are noexcept; clang-tidy does not model them through std::array.
// NOLINTNEXTLINE(bugprone-throwing-static-initialization)
alignas(kPageSize) constinit std::array<Pte, 512> Identity3 = []() noexcept {
  std::array<Pte, 512> table{};
  table[0] = Pte::largePage(0, MemoryPermissions::kReadExecute).global(true);
  table[510] = Pte::largePage(0, MemoryPermissions::kReadWriteExecute).global(true);
  return table;
}();

// The level 4 table cannot be built this way: its entries hold the physical addresses of other
// tables, which are linker-resolved, and reinterpret_cast is not allowed in a constant expression,
// so boot.S fills in the first gigabyte's two and archMapKernelLayout the rest. constinit
// guarantees static initialization; a dynamic initializer would run later from .init_array and wipe
// them.
alignas(kPageSize) constinit Pte Initial4[512] = {};

// The image where boot moved it, with 2 MB pages, until the kernel's own address space maps it a
// page at a time. Unused with aslr=0, when the image runs where it was linked.
alignas(kPageSize) constinit Pte Image3[512] = {};
alignas(kPageSize) constinit Pte Image2[512] = {};

// The level 2 table the framebuffer aperture is mapped through. A 1 GB page at level 3 would be
// one entry, but the gigabyte containing the framebuffer also holds the local APIC, the I/O APIC,
// other firmware devices at the top of the 32-bit space, and undecoded space, all of which would
// get one memory type. This table maps only the aperture and leaves the rest absent, so stray
// accesses fault instead of reaching a device.
alignas(kPageSize) constinit Pte Aperture2[512] = {};

// Maps a physical range through the boot page tables, before the kernel's own address space exists.
// Entry 509 is spare (0 is the identity map the 32-bit path runs in, 510 the kernel's alias), so
// the level 2 table there maps the gigabyte containing the range.
//
// Strong uncacheable rather than write-combining: for a medium page Pte treats the PAT bit as the
// page size bit, and strong uncacheable is the one type no MTRR can weaken into cacheable. That
// matters more than speed: a cacheable view of device memory is a machine check on some processors,
// and with CR4.MCE still clear a machine check is a silent reset. This mapping only exists to show
// boot's first output, and machineMapEarlyDevices replaces it with small pages once there is an
// allocator.
void *archMapBootAperture(physaddr_t physical, size_t size) {
  constexpr unsigned kApertureEntry = 509;
  auto base = physical & ~(kLargePageSize - 1);
  if (physical + size > base + kLargePageSize) {
    return nullptr;
  }

  auto first = physical & ~(kMediumPageSize - 1);
  auto last = (physical + size - 1) & ~(kMediumPageSize - 1);
  for (auto at = first; at <= last; at += kMediumPageSize) {
    Aperture2[(at - base) / kMediumPageSize] =
        Pte::mediumPage(at, MemoryPermissions::kReadWrite, MemoryCache::kStrongUncacheable)
            .global(true);
  }

  // Not global: the bit only applies to entries mapping a page, and this one points to a table.
  // Intel ignores it there; AMD requires it to be zero.
  Identity3[kApertureEntry] =
      Pte(Pte::Type::kPhysical, virtualAddressToPhysical(Aperture2), MemoryPermissions::kReadWrite);
  invalidateTlb();

  // Entry 510 is the gigabyte at kLinkMappingBase, so 509 is the gigabyte below it.
  return reinterpret_cast<void *>(kLinkMappingBase - kLargePageSize + (physical - base));
}

namespace {
// An entry naming `table`, which is part of the image. Not global: the bit means something only in
// an entry that maps a page, and AMD requires it clear in one that names a table.
Pte tableEntry(const Pte *table) {
  return Pte(Pte::Type::kPhysical, virtualAddressToPhysical(table),
             MemoryPermissions::kReadWriteExecute);
}

unsigned slotOf(uintptr_t address) { return (address >> 39) & 0x1ff; }

// The level 4 slots the direct map spans: its first, and the next unless it starts on the first's
// boundary.
unsigned directMapSlots(unsigned &first) {
  first = slotOf(Layout.directMap);
  return ((Layout.directMap / kLargePageSize) % 512) ? 2 : 1;
}
} // namespace

void archMapKernelLayout(uintptr_t virtualStart, uint64_t physicalStart, size_t size) {
  Initial4[Layout.selfMapSlot] = tableEntry(Initial4);

  unsigned first;
  auto slots = directMapSlots(first);
  for (unsigned slot = 0; slot < slots; ++slot) {
    Initial4[first + slot] = tableEntry(&DirectMap3[512 * slot]);
  }

  // Not global, so the switch to the kernel's own tables drops these translations, which are
  // writable and executable, with the rest of this table's.
  if (virtualStart != kLinkMappingBase + physicalStart) {
    for (size_t at = 0; at < size; at += kMediumPageSize) {
      Image2[((virtualStart + at) / kMediumPageSize) % 512] =
          Pte::mediumPage(physicalStart + at, MemoryPermissions::kReadWriteExecute);
    }

    Image3[(virtualStart / kLargePageSize) % 512] = tableEntry(Image2);
    Initial4[slotOf(virtualStart)] = tableEntry(Image3);
  }

  // Nothing here replaced an entry that was present, so this discards no translation boot relies
  // on; it only keeps the processor from holding on to the absence of these.
  switchPageTables(currentPageDirectory());
}

void archPrepareKernelAddressSpace() {
  // Allocate a new level 4 page table. Not global, since this entry points to a table.
  Pte level4 = tableEntry(KernelPageDirectory);

  // Add the self map and the direct map to the new table. The direct map now covers all of physical
  // memory, so reaching it is a plain addition. The image is not copied: it is mapped a page at a
  // time into the new table, at the same addresses as the 2 MB pages placeKernel put in this one.
  auto level4pte = static_cast<Pte *>(physicalAddressToVirtual(level4.physicalAddress()));
  level4pte[Layout.selfMapSlot] = level4;

  unsigned first;
  auto slots = directMapSlots(first);
  for (unsigned slot = first; slot < first + slots; ++slot) {
    level4pte[slot] = Initial4[slot];
  }

  // Switch current self-map to point to the new page table.
  Initial4[Layout.selfMapSlot].update(level4);
  invalidateTlb();
}

// Two pages below 1 MB for the AP trampoline: processors leaving INIT-SIPI start in real mode and
// can only address the first megabyte. The addresses must match what startup.S was assembled for.
void archReserveBootPages() {
  markPageRangeInUse(reinterpret_cast<physaddr_t>(StartApCode), size_t{2} * kPageSize);
}

void archActivateKernelAddressSpace() {
  // Start using the newly-constructed page tables, and drop what the boot tables' global pages left
  // behind: the alias of the first gigabyte, and the framebuffer's.
  switchPageTables(Initial4[Layout.selfMapSlot].physicalAddress());
  invalidateTlb();

  // Identity-map the AP startup pages. Done after the switch because the trampoline enables paging
  // and needs these addresses to mean the same thing in the address space it enters.
  mapPageRange(StartApCode, reinterpret_cast<physaddr_t>(StartApCode), size_t{2} * kPageSize,
               MemoryPermissions::kReadWrite);
}
} // namespace desktop::kernel::boot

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

// Initial L3 table: entry 0 identity-maps LargePageSize for the 32-bit boot path; entry 510
// maps it at kernel_mapping_addr for start64. Both are global and executable; only the
// kernel alias is writable. std::array permits sparse initialization with C++.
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
// so boot.asm fills it in. constinit guarantees static initialization; a dynamic initializer would
// run later from .init_array and wipe what boot.asm wrote.
alignas(kPageSize) constinit Pte Initial4[512] = {};

// The level 2 table the framebuffer aperture is mapped through. A 1 GB page at level 3 would be
// one entry, but the gigabyte containing the framebuffer also holds the local APIC, the I/O APIC,
// other firmware devices at the top of the 32-bit space, and undecoded space, all of which would
// get one memory type. This table maps only the aperture and leaves the rest absent, so stray
// accesses fault instead of reaching a device.
//
// boot.S also fills this in, for the markers it paints before any C++ runs, and points the same two
// level 3 entries at it. Both derive the layout from the framebuffer's base and size, so they
// agree.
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

  // Entry 510 is the kernel's gigabyte at kernel_mapping_addr, so 509 is the gigabyte below it.
  auto address = reinterpret_cast<uintptr_t>(&__kernel_mapping_start) - kLargePageSize;
  return reinterpret_cast<void *>(address + (physical - base));
}

void archPrepareKernelAddressSpace() {
  // Allocate a new level 4 page table. Not global, since this entry points to a table.
  Pte level4 = Pte(Pte::Type::kPhysical, virtualAddressToPhysical(KernelPageDirectory),
                   MemoryPermissions::kReadWriteExecute);

  // Add the self map and the direct map to the new table. The direct map now covers all of physical
  // memory, so reaching it is a plain addition.
  auto level4pte = static_cast<Pte *>(physicalAddressToVirtual(level4.physicalAddress()));
  level4pte[256] = level4;
  level4pte[510] = Initial4[510];

  // Switch current self-map to point to the new page table.
  Initial4[256].update(level4);
  invalidateTlb();
}

// Two pages below 1 MB for the AP trampoline: processors leaving INIT-SIPI start in real mode and
// can only address the first megabyte. The addresses must match what startup.S was assembled for.
void archReserveBootPages() {
  markPageRangeInUse(reinterpret_cast<physaddr_t>(StartApCode), size_t{2} * kPageSize);
}

void archActivateKernelAddressSpace() {
  // Start using the newly-constructed page tables.
  switchPageTables(Initial4[256].physicalAddress());

  // Identity-map the AP startup pages. Done after the switch because the trampoline enables paging
  // and needs these addresses to mean the same thing in the address space it enters.
  mapPageRange(StartApCode, reinterpret_cast<physaddr_t>(StartApCode), size_t{2} * kPageSize,
               MemoryPermissions::kReadWrite);
}
} // namespace desktop::kernel::boot

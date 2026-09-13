/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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

// The trampoline the application processors start on. A processor coming out of INIT-SIPI starts in
// real mode and can only be sent somewhere it can address, so these are below 1 MB, and they have
// to match what startup.S was assembled to run at.
void *StartApCode = reinterpret_cast<void *>(0x8000);
ApStartupData *StartApData = reinterpret_cast<ApStartupData *>(0x9000);

// Initial L3 table: entry 0 identity-maps LargePageSize for the 32-bit boot path; entry 510
// maps it at kernel_mapping_addr for start64. Both are global and executable; only the
// kernel alias is writable. std::array permits sparse initialization with C++.
// Pte operations are noexcept; clang-tidy does not model them through std::array.
// NOLINTNEXTLINE(bugprone-throwing-static-initialization)
constinit std::array<Pte, 512> Identity3 Aligned(kPageSize) = []() noexcept {
  std::array<Pte, 512> table{};
  table[0] = Pte::largePage(0, MemoryPermissions::kReadExecute).global(true);
  table[510] = Pte::largePage(0, MemoryPermissions::kReadWriteExecute).global(true);
  return table;
}();

// The level 4 table cannot be built this way. Its entries hold the physical
// addresses of other tables, which are linker-resolved symbols, and
// reinterpret_cast is not allowed in a constant expression -- so boot.asm
// still fills it in. It is constinit so that it is guaranteed to reach .bss by
// static initialization: a dynamic initializer would run afterwards, from
// .init_array, and wipe what boot.asm wrote.
constinit Pte Initial4[512] Aligned(kPageSize) = {};

// Reaches a physical range through the boot page tables, before the kernel's own address space
// exists. Entry 509 is spare -- 0 is the identity map the 32-bit path runs in and 510 is the
// kernel's alias -- so one gigabyte page there names the gigabyte the range falls in.
//
// Uncached rather than write combining: a large page's PAT bit is the page size bit, so
// Pte::largePage cannot express it. This mapping exists to put boot's first words on screen, and
// is replaced by machineMapEarlyDevices with small pages once there is an allocator.
void *archMapBootAperture(physaddr_t physical, size_t size) {
  constexpr unsigned kApertureEntry = 509;
  auto base = physical & ~(kLargePageSize - 1);
  if (physical + size > base + kLargePageSize) {
    return nullptr;
  }

  Identity3[kApertureEntry] =
      Pte::largePage(base, MemoryPermissions::kReadWrite, MemoryCache::kUncacheable).global(true);
  invalidateTlb();

  // Entry 510 is the kernel's own gigabyte at kernel_mapping_addr, so 509 is the gigabyte below it.
  auto address = reinterpret_cast<uintptr_t>(&__kernel_mapping_start) - kLargePageSize;
  return reinterpret_cast<void *>(address + (physical - base));
}

void archPrepareKernelAddressSpace() {
  // Allocate a new level 4 page table. Not global: the bit means something only in an entry that
  // maps a page, and every use of this one names a table.
  Pte level4 = Pte(Pte::Type::kPhysical, virtualAddressToPhysical(KernelPageDirectory),
                   MemoryPermissions::kReadWriteExecute);

  // Add the self-map and the direct map to the new page table. Reaching it is
  // a plain addition now that the direct map covers all of physical memory.
  auto level4pte = static_cast<Pte *>(physicalAddressToVirtual(level4.physicalAddress()));
  level4pte[256] = level4;
  level4pte[510] = Initial4[510];

  // Switch current self-map to point to the new page table.
  Initial4[256].update(level4);
  invalidateTlb();
}

// Two pages below 1 MB for the application processor trampoline, because a processor coming out of
// INIT-SIPI starts in real mode and can only be sent somewhere it can address. The addresses have
// to match what startup.S was assembled to run at.
void archReserveBootPages() {
  markPageRangeInUse(reinterpret_cast<physaddr_t>(StartApCode), size_t{2} * kPageSize);
}

void archActivateKernelAddressSpace() {
  // Start using the newly-constructed page tables.
  switchPageTables(Initial4[256].physicalAddress());

  // Identity map the AP startup pages. After the switch, because the trampoline runs with paging
  // off and needs the two addresses to mean the same thing in the address space it will enter.
  mapPageRange(StartApCode, reinterpret_cast<physaddr_t>(StartApCode), size_t{2} * kPageSize,
               MemoryPermissions::kReadWrite);
}
} // namespace desktop::kernel::boot

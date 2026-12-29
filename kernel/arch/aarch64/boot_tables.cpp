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
#include <iterator>
#include <kernel/boot.h>
#include <kernel/memory.h>

namespace desktop::kernel {

// The direct map's two level 1 tables, one 1 GB block per entry, reached through the one or two
// slots of the kernel root Layout.directMap spans. Empty here; initializeDirectMap() fills them
// once the size of physical memory is known, as on x86-64.
alignas(kPageSize) constinit Pte DirectMap3[1024] = {};

// The TTBR1 root, the kernel's only address space root. Unlike x86-64, where the kernel half is in
// every process's level 4 table and must be copied into each, the kernel here has its own
// translation base register, installed once by start.S and never reloaded.
//
// Its entries hold physical addresses of other tables, which depend on where the image was loaded,
// so start.S fills the linked image's and archMapKernelLayout the rest. constinit guarantees static
// initialization; a dynamic initializer would run later from .init_array and wipe live page tables.
alignas(kPageSize) constinit Pte KernelPageDirectory[512] = {};

namespace boot {

// The last slot of the boot tables. Entry 510, at kLinkMappingBase, is the gigabyte of Device
// memory mapEarlyDevices chooses, for the UART before mapIoSpace is available. Entry 511, which
// start.S fills, is KernelL2. The boot tables keep both until the kernel's own address space
// replaces them, which keeps only the Device gigabyte, at Layout.earlyDevices.
alignas(kPageSize) constinit Pte KernelL1[512] = {};

// The gigabyte the image is linked in, in 2 MB blocks: the image from the start, which start.S maps
// to wherever it was loaded, and from kBootMemoryEntry what mapBootMemory maps.
alignas(kPageSize) constinit Pte KernelL2[512] = {};
constexpr unsigned kBootMemoryEntry = 256;

// The identity map, live only for the few instructions between enabling the MMU and branching to
// the high half: the one 2 MB block holding them, wherever it is in physical memory. start.S fills
// all three tables.
//
// startup() removes it as soon as it runs high, since a writable, executable identity map in TTBR0
// is an alias of the image nothing should be able to use.
alignas(kPageSize) constinit Pte BootTtbr0L0[512] = {};
alignas(kPageSize) constinit Pte BootTtbr0L1[512] = {};
alignas(kPageSize) constinit Pte BootTtbr0L2[512] = {};

// The stack the boot processor starts on, also used by the initialization thread until the process
// manager gives it its own. Secondaries get pool-allocated stacks before they start.
alignas(kPageSize) uintptr_t InitialStack[0x600];

// The image where placeKernel moved it, with 2 MB blocks, and the Device gigabyte at
// Layout.earlyDevices, until the kernel's own address space exists. Unused with aslr=0, when both
// are where start.S mapped them.
alignas(kPageSize) constinit Pte ImageL1[512] = {};
alignas(kPageSize) constinit Pte ImageL2[512] = {};
alignas(kPageSize) constinit Pte EarlyDeviceL1[512] = {};

namespace {
// An entry naming `table`, which is part of the image. Table descriptors ignore the attributes;
// only the address and the two type bits count (see reservePte).
Pte tableEntry(const Pte *table) {
  return Pte(Pte::Type::kPhysical, virtualAddressToPhysical(table),
             MemoryPermissions::kReadWriteExecute)
      .global(true);
}

unsigned slotOf(uintptr_t address) { return (address >> 39) & 0x1ff; }
unsigned gigabyteOf(uintptr_t address) { return (address >> 30) & 0x1ff; }

// Each entry the boot tables gain was invalid before, so nothing can be cached for it and no
// invalidation is needed: only that the walker sees the stores before anything uses the addresses.
void publishEntries() {
  asm volatile("dsb ishst\n"
               "isb" ::
                   : "memory");
}
} // namespace

void mapEarlyDevices(physaddr_t address) {
  Layout.earlyDevicesPhysical = address & ~(kLargePageSize - 1);
  KernelL1[gigabyteOf(kLinkMappingBase)] =
      Pte::largePage(Layout.earlyDevicesPhysical, MemoryPermissions::kReadWrite,
                     MemoryCache::kStrongUncacheable)
          .global(true);
  publishEntries();
}

void archMapKernelLayout(uintptr_t virtualStart, uint64_t physicalStart, size_t size) {
  auto directMapSlot = slotOf(Layout.directMap);
  KernelPageDirectory[directMapSlot] = tableEntry(DirectMap3);
  if (gigabyteOf(Layout.directMap)) {
    KernelPageDirectory[directMapSlot + 1] = tableEntry(&DirectMap3[512]);
  }

  if (Layout.earlyDevices != kLinkMappingBase) {
    EarlyDeviceL1[gigabyteOf(Layout.earlyDevices)] = KernelL1[gigabyteOf(kLinkMappingBase)];
    KernelPageDirectory[slotOf(Layout.earlyDevices)] = tableEntry(EarlyDeviceL1);
  }

  if (Layout.slide) {
    for (size_t at = 0; at < size; at += kMediumPageSize) {
      ImageL2[((virtualStart + at) / kMediumPageSize) % 512] =
          Pte::mediumPage(physicalStart + at, MemoryPermissions::kReadWriteExecute).global(true);
    }

    ImageL1[gigabyteOf(virtualStart)] = tableEntry(ImageL2);
    KernelPageDirectory[slotOf(virtualStart)] = tableEntry(ImageL1);
  }

  publishEntries();
}

// Null if there is no room left.
static void *mapBootBlocks(physaddr_t physical, size_t size, MemoryCache cache) {
  static size_t next = kBootMemoryEntry;

  auto offset = physical % kMediumPageSize;
  auto blocks = (offset + size + kMediumPageSize - 1) / kMediumPageSize;
  if (blocks > std::size(KernelL2) - next) {
    return nullptr;
  }

  auto window = kLinkMappingBase + kLargePageSize + next * kMediumPageSize;
  for (size_t block = 0; block < blocks; ++block) {
    KernelL2[next++] = Pte::mediumPage(physical - offset + block * kMediumPageSize,
                                       MemoryPermissions::kReadWrite, cache)
                           .global(true);
  }

  publishEntries();
  return reinterpret_cast<void *>(window + offset);
}

void *mapBootMemory(physaddr_t physical, size_t size) {
  auto mapped = mapBootBlocks(physical, size, MemoryCache::kWriteBack);
  assert(mapped);
  return mapped;
}

void *archMapBootAperture(physaddr_t physical, size_t size) {
  return mapBootBlocks(physical, size, MemoryCache::kWriteCombining);
}

// There is no AP trampoline: secondaries start at an address the kernel chooses rather than one the
// firmware fixes, so nothing needs placing below 1 MB or reserving in kernel/memory/init.cpp.
ApStartupData ApStartup;
void *StartApCode = nullptr;
ApStartupData *StartApData = &ApStartup;

} // namespace boot
} // namespace desktop::kernel

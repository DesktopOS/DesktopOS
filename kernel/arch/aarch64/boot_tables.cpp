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

namespace desktop::kernel {

// The direct map's level 1 table, one 1 GB block per entry, reached through slot 510 of the kernel
// root. Empty here; initializeDirectMap() fills it once the size of physical memory is known, as on
// x86-64.
alignas(kPageSize) constinit Pte DirectMap3[512] = {};

// The TTBR1 root, the kernel's only address space root. Unlike x86-64, where the kernel half is in
// every process's level 4 table and must be copied into each, the kernel here has its own
// translation base register, installed once by start.S and never reloaded.
//
// Its two entries hold physical addresses of other tables, which are linker-resolved rather than
// constant expressions, so start.S fills them. constinit guarantees static initialization; a
// dynamic initializer would run later from .init_array and wipe live page tables.
alignas(kPageSize) constinit Pte KernelPageDirectory[512] = {};

namespace boot {

// Early global 1 GB mappings: slot 511 covers kernel RAM; slot 510 maps Device
// memory for PL011 access before mapIoSpace is available.
// Pte operations are noexcept; clang-tidy does not model them through std::array.
// NOLINTNEXTLINE(bugprone-throwing-static-initialization)
alignas(kPageSize) constinit std::array<Pte, 512> KernelL1 = []() noexcept {
  std::array<Pte, 512> table{};
  table[510] = Pte::largePage(0, MemoryPermissions::kReadWrite, MemoryCache::kStrongUncacheable)
                   .global(true);
  table[511] = Pte::largePage(0x40000000, MemoryPermissions::kReadWriteExecute).global(true);
  return table;
}();

// The identity map, live only for the few instructions between enabling the MMU and branching to
// the high half. Slot 1 of the level 1 table is the gigabyte at physical 0x40000000, where the virt
// board's RAM (and so the kernel) is.
//
// startup() removes it as soon as it runs high, since a writable, executable identity map in TTBR0
// would make null dereferences succeed.
alignas(kPageSize) constinit Pte BootTtbr0L0[512] = {};

// NOLINTNEXTLINE(bugprone-throwing-static-initialization)
alignas(kPageSize) constinit std::array<Pte, 512> BootTtbr0L1 = []() noexcept {
  std::array<Pte, 512> table{};
  table[1] = Pte::largePage(0x40000000, MemoryPermissions::kReadWriteExecute).global(true);
  return table;
}();

// The stack the boot processor starts on, also used by the initialization thread until the process
// manager gives it its own. Secondaries get pool-allocated stacks before they start.
alignas(kPageSize) uintptr_t InitialStack[0x600];

// There is no AP trampoline: secondaries start at an address the kernel chooses rather than one the
// firmware fixes, so nothing needs placing below 1 MB or reserving in kernel/memory/init.cpp.
static ApStartupData BootApStartupData;
void *StartApCode = nullptr;
ApStartupData *StartApData = &BootApStartupData;

// Nothing to map: debug output goes to a UART that machineMapEarlyDevices programs, so boot can
// report before an address space exists without a framebuffer.
void *archMapBootAperture(physaddr_t, size_t) { return nullptr; }

} // namespace boot
} // namespace desktop::kernel

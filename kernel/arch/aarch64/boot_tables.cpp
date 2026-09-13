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

namespace desktop::kernel {

// The direct map's level 1 table, one 1 GB block per entry, reached through slot 510 of the kernel
// root. Left empty here and filled by initializeDirectMap() once the size of physical memory is
// known, exactly as on x86-64.
constinit Pte DirectMap3[512] Aligned(kPageSize) = {};

// The TTBR1 root, and the only address space root the kernel ever has: unlike x86-64, where the
// kernel's half lives in every process's level 4 table and has to be copied into each new one, the
// kernel here has a translation base register to itself and this table is installed once, by
// start.S, and never reloaded.
//
// Its two entries hold the physical addresses of other tables, which are linker-resolved and so not
// constant expressions, which is why start.S fills them. constinit is what guarantees it reaches
// .bss by static initialization: a dynamic initializer would run afterwards, from .init_array, and
// wipe live page tables.
constinit Pte KernelPageDirectory[512] Aligned(kPageSize) = {};

namespace boot {

// Early global 1 GiB mappings: slot 511 covers kernel RAM; slot 510 maps Device
// memory for PL011 access before mapIoSpace is available.
// Pte operations are noexcept; clang-tidy does not model them through std::array.
// NOLINTNEXTLINE(bugprone-throwing-static-initialization)
constinit std::array<Pte, 512> KernelL1 Aligned(kPageSize) = []() noexcept {
  std::array<Pte, 512> table{};
  table[510] = Pte::largePage(0, MemoryPermissions::kReadWrite, MemoryCache::kStrongUncacheable)
                   .global(true);
  table[511] = Pte::largePage(0x40000000, MemoryPermissions::kReadWriteExecute).global(true);
  return table;
}();

// The identity map, live only across the handful of instructions between enabling the MMU and
// branching to the high half. Slot 1 of the level 1 table is the gigabyte at physical 0x40000000,
// which is where the virt board's RAM -- and so the kernel -- is.
//
// Torn down by startup() as soon as it is running high, because leaving TTBR0 pointing at a
// writable, executable identity map is the kind of thing that makes a null dereference succeed.
constinit Pte BootTtbr0L0[512] Aligned(kPageSize) = {};

// NOLINTNEXTLINE(bugprone-throwing-static-initialization)
constinit std::array<Pte, 512> BootTtbr0L1 Aligned(kPageSize) = []() noexcept {
  std::array<Pte, 512> table{};
  table[1] = Pte::largePage(0x40000000, MemoryPermissions::kReadWriteExecute).global(true);
  return table;
}();

// The stack this processor boots on, and the one the initialization thread runs on until the
// process manager gives it one of its own. A secondary is given a stack of its own, out of the
// pool, by the time it is started.
uintptr_t InitialStack[0x600] Aligned(kPageSize);

// There is no application processor trampoline: a secondary is started at an address of the
// kernel's choosing rather than at one the firmware fixes, so there is nothing to place below 1 MB
// and nothing for kernel/memory/init.cpp to mark.
static ApStartupData BootApStartupData;
void *StartApCode = nullptr;
ApStartupData *StartApData = &BootApStartupData;

// Nothing to map: this board's debug output is a UART that machineMapEarlyDevices programs, so boot
// can report itself before an address space exists without reaching a framebuffer to do it.
void *archMapBootAperture(physaddr_t, size_t) { return nullptr; }

} // namespace boot
} // namespace desktop::kernel

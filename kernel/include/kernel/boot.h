/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Boot and early initialization
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/system.h>
#include <cassert>
#include <cstdint>
#include <desktop/export.h>
#include <desktop/types.h>
#include <kernel/memory.h>

// The image's first byte, its ELF header, and the end of its .bss. Each is defined by link.ld
// relative to a section, so code reaching it relative to itself finds where the image runs
// (kernel/layout.md).
extern void *__executable_start Hidden;
extern void *_end Hidden;

namespace desktop::kernel::boot {
// A physical address range as firmware describes it: a devicetree /memory node, a UEFI memory map
// run, a register window. Defined here because the page database is built from a list of them.
struct MemoryRange {
  physaddr_t start;
  uint64_t size;
};

// The most ranges a machine may pass to initializePageDatabase. A devicetree has one node per bank,
// in single digits; a UEFI memory map has dozens of descriptors, which the loader coalesces but
// cannot bound. This leaves room for both.
//
// kMaxRegions is twice this, and memory/init.cpp keeps three arrays that size while building the
// database, which is why they are static rather than on InitialStack.
constexpr size_t kMaxMemoryRanges = 192;

int initializationThread(void *context);

// Where the boot loader was read from, for systemBootSource. False on a machine whose loader does
// not say.
bool bootSource(desktop::SystemBootSource &source);

// Parts of memory bring-up outside the memory manager, called from initializeMemory() in this
// order:
//
// archReserveBootPages            pages the firmware handoff or processor startup still uses.
// archPrepareKernelAddressSpace   build the kernel's final address space.
// machineMapEarlyDevices          map devices needed before the switch; the console is one, and a
//                                 panic after the switch would otherwise have nowhere to go.
// archActivateKernelAddressSpace  switch to it.
void archActivateKernelAddressSpace();
void archPrepareKernelAddressSpace();
void archReserveBootPages();
void machineMapEarlyDevices();

// Maps a physical range at a virtual address with small pages, reserving each entry first. Exposed
// for the hooks above, which live elsewhere.
void mapPageRange(void *address, physaddr_t physical, size_t size, MemoryPermissions permissions,
                  MemoryCache cache = MemoryCache::kWriteBack);

// Maps a physical range through the boot page tables, for what must be reachable before there is an
// address space or allocator: on the PC, the firmware framebuffer, so a fault between kernel entry
// and machineMapEarlyDevices can be reported. Returns null if the range crosses the gigabyte it
// starts in. Unavailable once the kernel's own tables are loaded.
void *archMapBootAperture(physaddr_t physical, size_t size);

void initializeDebugging();
void initializeExceptionHandling();
void initializeKernel();
void initializeMemory();
void initializeProcessManager();
void initializeProcessors();

// Builds the page database from the memory the machine reported. Ranges need not be sorted, page
// aligned or unique; the result is one region per usable run, with every page available but none
// yet allocatable.
//
// Ranges are split at 4 GB, so a request limited below it selects a region instead of searching
// one, and truncated to what the direct map can reach.
//
// The database itself is kept in the memory it describes, clear of every range named to
// markPageRangeInUse and markDevicePages, so a machine names what its boot loader left in memory
// first.
void initializePageDatabase(const MemoryRange *ranges, size_t count);

// Marks the kernel's image in use, from the program headers initializeMemory maps it by. Under the
// same conditions as markPageRangeInUse, which it calls.
void reserveKernelImage();

// Permanently removes pages from what may be allocated: the kernel image, the boot archive,
// firmware reservations, the page database itself. Every page must be in the ranges
// initializePageDatabase is given. No physical pageset a program asks for may cover them.
//
// Only valid before initializeMemory publishes free memory. A reservation after that is a bug, and
// the page states make it fail loudly. One before initializePageDatabase is kept, and made there.
void markPageRangeInUse(physaddr_t address, size_t size);

// As markPageRangeInUse, for RAM published as a device, which a holder of physical-memory may map:
// the RAM disks the loader placed. A page both calls name stays the kernel's.
void markDevicePages(physaddr_t address, size_t size);

// Refuses physical pagesets over a range outside the page database that the kernel runs or trusts:
// the firmware's runtime services, which a panic calls. Returns false, refusing nothing more, once
// the kernel's table of such ranges is full, and the caller must then stop relying on the range.
// Only valid before user space starts, since containsKernelMemory reads the table without a lock.
bool withholdFirmwareRange(physaddr_t address, size_t size);

// The physical address of a byte of the image, through whichever mapping of it the caller runs in:
// the link address before boot moves the image, its slid address after. Not for anything else, such
// as a firmware structure boot mapped, nor before placeKernel.
template <class T> physaddr_t virtualAddressToPhysical(T address) {
  auto addr = reinterpret_cast<uintptr_t>(address);
  auto start = reinterpret_cast<uintptr_t>(&__executable_start);
  assert(addr >= start);
  return Layout.imagePhysical + (addr - start);
}

extern uintptr_t InitialStack[0x600];
} // namespace desktop::kernel::boot

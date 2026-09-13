/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Boot and early initialization
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <cassert>
#include <cstdint>
#include <desktop/types.h>
#include <kernel/memory.h>

extern void *__executable_start Weak;
extern void *__kernel_mapping_start Weak;

namespace desktop::kernel::boot {
// A range of physical addresses, as a machine's firmware describes one: a devicetree /memory node,
// a Multiboot2 map entry, a register window. Here rather than beside either machine because the
// page database is built out of a list of them.
struct MemoryRange {
  physaddr_t start;
  uint64_t size;
};

// The most ranges a machine may hand to initializePageDatabase. A devicetree names one node per
// bank and stays in single figures; a UEFI memory map is dozens of descriptors, which the loader
// coalesces into runs before it gets here but cannot promise a bound on. This is room to spare for
// both rather than a number either is near.
//
// kMaxRegions is twice this, and memory/init.cpp holds three arrays of that many entries while it
// builds the database. They are static rather than automatic because at this size they no longer
// fit on InitialStack.
constexpr size_t kMaxMemoryRanges = 192;

int initializationThread(void *context);

// The parts of bringing up memory that are not the memory manager's to know about, called from
// initializeMemory() in the order they appear here.
//
// archReserveBootPages   pages the firmware handoff or the processor startup path is still using.
// archPrepareKernelAddressSpace   build the address space the kernel will run in from here on.
// machineMapEarlyDevices          devices that have to be mapped before the switch, because the
//                                 console is one of them and a panic after it would have nowhere
//                                 to go.
// archActivateKernelAddressSpace  start using it.
void archActivateKernelAddressSpace();
void archPrepareKernelAddressSpace();
void archReserveBootPages();
void machineMapEarlyDevices();

// Maps a physical range at a virtual address with small pages, reserving each entry first. Exposed
// because the hooks above are the callers that need it, and they are not in this file.
void mapPageRange(void *address, physaddr_t physical, size_t size, MemoryPermissions permissions,
                  MemoryCache cache = MemoryCache::kWriteBack);

// Maps a physical range through the boot page tables, for what has to be reachable before there is
// an address space or an allocator: on the PC that is the firmware's framebuffer, so that a fault
// between kernel entry and machineMapEarlyDevices has somewhere to report itself. Null if the range
// crosses the gigabyte it starts in. Not available once the kernel's own tables are loaded.
void *archMapBootAperture(physaddr_t physical, size_t size);

void initializeDebugging();
void initializeExceptionHandling();
void initializeKernel();
void initializeMemory();
void initializeProcessManager();
void initializeProcessors();

// Builds the page database over the memory the machine found. The ranges need not be sorted,
// page aligned or free of duplicates; what comes back is one region per usable run, with every
// page of it available and none of it allocatable yet.
//
// Ranges are cut where a cut makes a later answer cheap -- at four gigabytes, so that a request
// bounded below it is a choice of region rather than a search inside one -- and truncated to what
// the direct map can reach.
void initializePageDatabase(const MemoryRange *ranges, size_t count);

// Takes pages out of what the machine may allocate, permanently: the kernel image, the boot
// archive, a firmware reservation, the page database's own pages. Every page must be one the
// database knows about and one that nothing has claimed yet.
//
// Only before initializeMemory publishes the free memory. A reservation made after that point is
// a bug, and the page states are arranged so that it is a loud one.
void markPageRangeInUse(physaddr_t address, size_t size);

template <class T> physaddr_t virtualAddressToPhysical(T address) {
  auto addr = reinterpret_cast<uintptr_t>(address);
  auto start = reinterpret_cast<uintptr_t>(&__kernel_mapping_start);
  assert(addr >= start);
  return addr - start;
}

extern uintptr_t InitialStack[0x600];
} // namespace desktop::kernel::boot

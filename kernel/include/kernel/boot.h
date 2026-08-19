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
void mapPageRange(void *address, physaddr_t physical, size_t size, MemoryPermissions permissions);

void initializeDebugging();
void initializeExceptionHandling();
void initializeKernel();
void initializeMemory();
void initializePageDatabase(physaddr_t highestAvailable, physaddr_t topOfRange);
void initializeProcessManager();
void initializeProcessors();
void markPageRangeFree(physaddr_t address, size_t size);
void markPageRangeInUse(physaddr_t address, size_t size);

template <class T> physaddr_t virtualAddressToPhysical(T address) {
  auto addr = reinterpret_cast<uintptr_t>(address);
  auto start = reinterpret_cast<uintptr_t>(&__kernel_mapping_start);
  assert(addr >= start);
  return addr - start;
}

extern uintptr_t InitialStack[0x600];
} // namespace desktop::kernel::boot

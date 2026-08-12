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
void initializeDebugging();
void initializeExceptionHandling();
void initializeKernel();
void initializeMemory();
void initializeObjectManager();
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

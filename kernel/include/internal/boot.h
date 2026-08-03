/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Boot and early initialization (internal)
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <cassert>
#include <desktop/memory.h>
#include <desktop/types.h>
#include <internal/kernel.h>
#include <internal/memory.h>

extern void *__executable_start Weak;
extern void *__kernel_mapping_start Weak;

namespace desktop::kernel::boot {
struct GdtRegister {
  uint16_t limit;
  uint64_t base;
} Packed(2);

struct ApStartupData {
  //
  // tempGdt must be 16 byte-aligned, and ApStartupData is page-aligned. It mirrors GdtBsp, so the
  // two sizes have to move together.
  //
  uint32_t tempGdt[16];
  uint32_t *gdt;
  void (*initializeProcessor)();
  ProcessorControlBlock *pcb;
  uint32_t pageDirectory;
  GdtRegister gdtr;
  volatile bool initFinished;
};

int initializationThread(void *context);
void initializeConsole();
void initializeDebugging();
void initializeDriverDatabase(const char *configuration);
void initializeExceptionHandling();
void initializeIo();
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
extern void *StartApCode;
extern ApStartupData *StartApData;
} // namespace desktop::kernel::boot

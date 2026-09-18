/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Application processor startup
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <arch/descriptor.h>
#include <cstdint>
#include <kernel/kernel.h>

namespace desktop::kernel::boot {
struct ApStartupData {
  // tempGdt must be 16 byte-aligned, and ApStartupData is page-aligned. It mirrors GdtBsp, so the
  // two sizes have to move together.
  uint32_t tempGdt[18];
  uint32_t *gdt;
  void (*initializeProcessor)();
  ProcessorControlBlock *pcb;
  uint32_t pageDirectory;
  GdtRegister gdtr;
  volatile bool initFinished;
};

extern void *StartApCode;
extern ApStartupData *StartApData;

void initializeBootPat();
} // namespace desktop::kernel::boot

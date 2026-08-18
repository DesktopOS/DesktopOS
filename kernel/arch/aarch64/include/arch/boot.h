/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Application processor startup
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <cstdint>
#include <kernel/kernel.h>

namespace desktop::kernel::boot {
// Secondary processors are not started yet. On the virt board they are held powered off by PSCI and
// never reach the kernel's entry point at all until it issues CPU_ON, which is the opposite of the
// x86-64 arrangement, where the trampoline has to exist before the INIT-SIPI that jumps to it.
//
// The structure is declared because kernel/process/init.cpp waits on initFinished, and the two
// pointers because kernel/memory/init.cpp marks the pages they name. Both are null here, and
// archReserveBootPages() has nothing to reserve.
struct ApStartupData {
  ProcessorControlBlock *pcb;
  volatile bool initFinished;
};

extern void *StartApCode;
extern ApStartupData *StartApData;
} // namespace desktop::kernel::boot

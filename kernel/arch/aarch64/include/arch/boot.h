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
// Startup parameters for a secondary CPU, read at their physical address with the
// MMU off. CPUs start serially through PSCI CPU_ON; wait for initFinished before
// reusing this block.
struct ApStartupData {
  ProcessorControlBlock *pcb;

  // The top of the stack it is to run on, and the kernel's translation root. The root is not
  // KernelPageDirectory: that is the one start.S came up on, and the kernel replaced it during boot
  // with one built a page at a time from its own program headers.
  uintptr_t stack;
  physaddr_t kernelRoot;

  volatile bool initFinished;
};

// Where a secondary begins, with the MMU off. Its address is what PSCI is given, so it is used as a
// physical address rather than called.
extern "C" void secondaryEntry();

// And where the assembly there ends up, once that processor is running high with a stack. It does
// not return: the scheduler takes the processor and runs its idle thread on the idle thread's own
// stack, leaving the one this arrived on.
void applicationProcessorStartup() NoReturn;

// Named by kernel/memory/init.cpp, which marks the pages a trampoline occupies. There is no
// trampoline here, so there is nothing to mark.
extern void *StartApCode;
extern ApStartupData *StartApData;

// Turns on every processor the machine described that is not this one, one at a time, and does not
// return until each has an idle thread running. The affinities and the two PSCI values come from
// the board rather than from this architecture -- how a processor is turned on is firmware, and
// firmware is the machine's.
void startProcessors(const uint64_t *affinities, size_t count, bool hypervisorCall, uint32_t cpuOn);

// One call into whatever implements PSCI, through the conduit the devicetree named. Negative is the
// interface's own error; a function that works does not always return at all.
//
// Exposed because stopping the machine is PSCI too and belongs to the board rather than here. The
// conduit is established by startProcessors, so nothing may call this before the processors have
// been counted.
int64_t psciCall(uint32_t function, uint64_t first, uint64_t second, uint64_t third);
} // namespace desktop::kernel::boot

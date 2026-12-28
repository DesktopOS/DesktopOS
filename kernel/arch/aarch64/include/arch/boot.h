/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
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

  // The stack to run on, and the kernel's translation root. Not KernelPageDirectory, which start.S
  // came up on; boot replaced it with a root built page by page from the program headers.
  uintptr_t stack;
  physaddr_t kernelRoot;

  // What turns a physical address in the image into the address it runs at: the image's start less
  // its physical address, which includes the slide (kernel/layout.md).
  uintptr_t virtualOffset;

  volatile bool initFinished;
};

// Secondary entry point, with the MMU off. Its physical address is passed to PSCI; it is not
// called.
extern "C" void secondaryEntry();

// Where secondaries end up once running high with a stack. Does not return: the scheduler runs the
// idle thread on its own stack, abandoning this one.
void applicationProcessorStartup() NoReturn;

// Maps RAM the firmware left something in through the boot page tables, for reading it before the
// direct map exists, and returns its address there. Up to 4 MB, and one place: a second call may
// ask for more or less of what the first did, but not for something elsewhere. Gone once the
// kernel's own address space is loaded.
void *mapBootMemory(physaddr_t physical, size_t size);

// Referenced by kernel/memory/init.cpp to reserve the trampoline's pages. There is no trampoline
// here, so nothing is reserved.
extern void *StartApCode;
extern ApStartupData *StartApData;

// What StartApData points to, which start.S reads by name, at its physical address, before the MMU
// is on.
extern ApStartupData ApStartup;

// Counts the ASIDs there are to give out (kernel/memory/memory.md#address-space-tags). Every
// processor is assumed to have as many as the boot processor.
void initializeAddressSpaceTags();

// Starts every other processor the machine describes, one at a time, returning once each has an
// idle thread running. The affinities and PSCI values come from the board, since starting
// processors is a firmware matter.
void startProcessors(const uint64_t *affinities, size_t count, bool hypervisorCall, uint32_t cpuOn);

// Calls PSCI through the conduit the devicetree specified. Negative values are PSCI errors; some
// functions do not return when they succeed.
//
// Exposed because powering off also uses PSCI and belongs to the board. startProcessors establishes
// the conduit, so nothing may call this before processors are counted.
int64_t psciCall(uint32_t function, uint64_t first, uint64_t second, uint64_t third);
} // namespace desktop::kernel::boot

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
// MMU off. CPUs start one at a time; wait for initFinished before reusing this block.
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

// Secondary entry point, with the MMU off. The firmware is given its physical address; it is not
// called.
extern "C" void secondaryEntry();

// Where secondaries end up once running high with a stack. Does not return: the scheduler runs the
// idle thread on its own stack, abandoning this one.
void applicationProcessorStartup() NoReturn;

// Maps RAM the firmware left something in through the boot page tables, for reading it before the
// direct map exists, and returns its address there. Each call maps something more, for up to 512 MB
// of the 2 MB blocks they are in. All gone once the kernel's own address space is loaded.
void *mapBootMemory(physaddr_t physical, size_t size);

// Maps the gigabyte `address` is in as Device memory, for the serial port there, which boot reports
// through long before mapIoSpace works (earlyDeviceAddress). Called once, before
// archMapKernelLayout gives the gigabyte its place.
void mapEarlyDevices(physaddr_t address);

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

// A processor as the firmware describes it.
struct ProcessorDescription {
  // MPIDR_EL1's affinity fields.
  uint64_t affinity = 0;

  // Where the processor waits for the address to start at, for one the firmware left spinning
  // rather than off. Zero for one PSCI starts.
  physaddr_t releaseAddress = 0;

  // How much the processor does per cycle against the machine's others, or zero if not said.
  uint32_t workPerCycle = 0;

  // The `identifier` of the SpeedDescription it runs by, or zero.
  uint32_t speeds = 0;

  // Whether it is one that can turn its own power off while it waits for an interrupt, as Apple's
  // M1 generation does.
  bool turnsOffToWait = false;
};

// The most processors the kernel starts: ProcessorControlBlock::ipiRequesters has a bit for each.
constexpr size_t kMaxProcessors = 64;

// Starts every other processor the machine describes, one at a time, returning once each has an
// idle thread running.
void startProcessors(const ProcessorDescription *processors, size_t count);

// Says how PSCI is called, on a machine that has it: through hvc, or smc, and with which function
// ID for CPU_ON.
void setPsci(bool hypervisorCall, uint32_t cpuOn);

// Whether setPsci was called.
bool hasPsci();

// Calls PSCI, which the machine must have. Negative values are PSCI errors; some functions do not
// return when they succeed. Exposed because powering off also uses PSCI and belongs to the board.
int64_t psciCall(uint32_t function, uint64_t first, uint64_t second, uint64_t third);
} // namespace desktop::kernel::boot

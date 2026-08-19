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
// What a secondary processor is told, and how it says it has arrived.
//
// On this board a secondary is held powered off until the kernel issues a PSCI CPU_ON naming an
// address to start at, which is the opposite of the x86-64 arrangement: there the trampoline has to
// exist at a real-mode address before the INIT-SIPI that jumps to it, and here there is nothing to
// place anywhere and nothing for archReserveBootPages() to reserve.
//
// One of these rather than one per processor, because they are started one at a time: the primary
// fills it in, asks for a processor, and waits for initFinished before it fills it in again.
//
// It is read with the MMU off, so everything in it is a value rather than a reference to somewhere
// the secondary cannot yet reach. secondaryEntry finds it at its physical address, which on this
// board is its own address less the kernel mapping.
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
} // namespace desktop::kernel::boot

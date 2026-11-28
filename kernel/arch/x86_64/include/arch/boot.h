/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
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

  // The top of the stack the trampoline starts on, where the image runs: the trampoline is copied
  // below 1 MB, so it cannot find the image relative to itself.
  uintptr_t stack;
  uint32_t pageDirectory;
  GdtRegister gdtr;
  volatile bool initFinished;
};

extern void *StartApCode;
extern ApStartupData *StartApData;

// The page attribute table every processor runs with. Its entries are listed where
// initializeProcessor writes it.
inline constexpr uint64_t kKernelPat = 0x0007040100070406;

void initializeBootPat();

// Whether cr4.SMAP is set, written by the boot processor before anything reaches ring three. The
// entry stubs in kernel.S read it to clear rflags.AC on the way in from ring three, which an
// interrupt gate leaves as the program had it, and which would otherwise lift SMAP for the kernel
// until the frame returns. clac is an invalid opcode on a processor without SMAP, hence the flag.
extern bool SupervisorAccessPrevention;

// The parts of a processor's setup that power removes and that are the same on every start: the
// system call target registers, and the local APIC's enable, vector table masks and timer mode.
// Called by initializeProcessor at boot and again on waking from suspend; see
// arch/x86_64/sleep.cpp.
void initializeSystemCallRegisters();
void initializeLocalApic();

// Stops the PIT's periodic interrupt, which firmware starts and the kernel does not use: the local
// APIC times everything after calibration. Its line stays unmasked from boot.
void stopLegacyTimer();

// The CMOS clock, in seconds since the epoch. Read until two readings agree, so a clock update
// between two of its registers is not mixed into the result.
uint64_t readCmosClock();
} // namespace desktop::kernel::boot

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Exception and interrupt entry points
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <arch/context.h>
#include <boost/intrusive/slist.hpp>
#include <kernel/processor.h>
#include <kernel/spinlock.h>

namespace desktop::kernel {
// One handler registration on an interrupt line. Several may share a line; each is called in turn
// until one recognizes the interrupt.
//
// Named for what it holds rather than the line, since Interrupt is the kernel object programs hold
// handles to (see <kernel/interrupt.h>).
struct Isr : public boost::intrusive::slist_base_hook<> {
  void *context;
  IsrFunction isr;
};

// The sixteen VBAR_EL1 entries, in architectural order. The low two bits are the exception kind and
// the next two its origin, so the entry stubs pass the index rather than a decoded pair.
enum class ExceptionVector : uint64_t {
  kCurrentSpelZeroSynchronous,
  kCurrentSpelZeroIrq,
  kCurrentSpelZeroFiq,
  kCurrentSpelZeroSerror,
  kCurrentSynchronous,
  kCurrentIrq,
  kCurrentFiq,
  kCurrentSerror,
  kLowerSynchronous,
  kLowerIrq,
  kLowerFiq,
  kLowerSerror,
  kLowerAarch32Synchronous,
  kLowerAarch32Irq,
  kLowerAarch32Fiq,
  kLowerAarch32Serror,
};

// ESR_EL1. The exception class is the top six bits and determines how to read the rest; the
// instruction-specific syndrome is the low 25 bits.
constexpr uint64_t exceptionClass(uint64_t esr) { return esr >> 26; }
constexpr uint64_t exceptionSyndrome(uint64_t esr) { return esr & 0x1ffffff; }

constexpr uint64_t kEsrUnknown = 0b000000;
constexpr uint64_t kEsrTrappedWfx = 0b000001;
constexpr uint64_t kEsrIllegalExecution = 0b001110;
constexpr uint64_t kEsrSvcAarch64 = 0b010101;
constexpr uint64_t kEsrInstructionAbortLower = 0b100000;
constexpr uint64_t kEsrInstructionAbortCurrent = 0b100001;
constexpr uint64_t kEsrProgramCounterAlignment = 0b100010;
constexpr uint64_t kEsrDataAbortLower = 0b100100;
constexpr uint64_t kEsrDataAbortCurrent = 0b100101;
constexpr uint64_t kEsrStackPointerAlignment = 0b100110;
constexpr uint64_t kEsrFloatingPoint = 0b101100;
constexpr uint64_t kEsrBreakpointLower = 0b110000;
constexpr uint64_t kEsrBreakpointCurrent = 0b110001;
constexpr uint64_t kEsrSoftwareStepLower = 0b110010;
constexpr uint64_t kEsrWatchpointLower = 0b110100;
constexpr uint64_t kEsrBrk = 0b111100;

// The write-not-read bit of a data abort's syndrome: whether the faulting access was a store.
constexpr uint64_t kAbortWriteNotRead = 1 << 6;

// SPSR_EL1's mode field. Zero is EL0t, the only way user mode is entered, so any other value means
// the frame interrupted the kernel.
constexpr uint64_t kSpsrModeMask = 0xf;
constexpr uint64_t kSpsrModeEl0 = 0;

constexpr bool fromUserMode(const TrapFrame *frame) {
  return (frame->spsr & kSpsrModeMask) == kSpsrModeEl0;
}

// The vector table and its return path, both in arch/aarch64/vectors.S; neither can be called as a
// normal function.
extern "C" void exceptionVectors();
extern "C" void exceptionReturn() NoReturn;

// Returns nonzero when the interrupted code should not simply resume: the scheduler was asked to
// choose again, which means returning on another thread's stack. vectors.S acts on it.
uint64_t exceptionDispatch(uint64_t vector, TrapFrame *frame);

// The two synchronous exceptions that are not failures. Both are reached from exceptionDispatch
// rather than the vector table: an entry's 32 instructions all go to saving the frame, so ESR_EL1
// is decoded in C++.
void systemCallHandler(TrapFrame *frame);
void pageFaultHandler(TrapFrame *frame);

} // namespace desktop::kernel

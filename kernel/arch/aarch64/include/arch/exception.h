/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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
// One registration on an interrupt line. Several may share a line, and each is asked in turn until
// one says it recognised the interrupt.
//
// Named for what it holds rather than for the line, because Interrupt is the kernel object a
// program holds a handle to -- see <kernel/interrupt.h>.
struct Isr : public boost::intrusive::slist_base_hook<> {
  void *context;
  IsrFunction isr;
};

// The sixteen entries of the table VBAR_EL1 names, in the order the architecture lays them out. The
// low two bits are the kind of exception and the next two are where it came from, which is why the
// index is what the entry stubs pass rather than a decoded pair.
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

// ESR_EL1. The exception class is the top six bits and says how to read the rest; the instruction
// specific syndrome is the low 25.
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
constexpr uint64_t kEsrBrk = 0b111100;

// The write-not-read bit of a data abort's syndrome, which is what says whether the access that
// faulted was a store.
constexpr uint64_t kAbortWriteNotRead = 1 << 6;

// SPSR_EL1's mode field. Zero is EL0t, which is the only way user mode is entered, so a frame whose
// saved mode is anything else was interrupted in the kernel.
constexpr uint64_t kSpsrModeMask = 0xf;
constexpr uint64_t kSpsrModeEl0 = 0;

constexpr bool fromUserMode(const TrapFrame *frame) {
  return (frame->spsr & kSpsrModeMask) == kSpsrModeEl0;
}

// The table itself, and the return path out of it. Both are in arch/aarch64/vectors.S and neither
// is callable as an ordinary function.
extern "C" void exceptionVectors();
extern "C" void exceptionReturn() NoReturn;

// Returns non-zero when the interrupted code should not simply be resumed: the scheduler has been
// asked to choose again, and doing that means coming back on another thread's stack. The vector
// path in vectors.S is what acts on it.
uint64_t exceptionDispatch(uint64_t vector, TrapFrame *frame);

// The two synchronous exceptions that are not failures. Both are reached from exceptionDispatch
// rather than from the vector table: an entry has thirty-two instructions to work with and every
// one of them goes on saving the frame, so which kind of synchronous exception this was is a
// question about ESR_EL1 and is asked in C++.
void systemCallHandler(TrapFrame *frame);
void pageFaultHandler(TrapFrame *frame);

} // namespace desktop::kernel

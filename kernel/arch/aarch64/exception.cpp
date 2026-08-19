/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Exception support
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/context.h>
#include <arch/exception.h>
#include <kernel/boot.h>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/processor.h>

namespace desktop::kernel {
namespace {

// The exception classes this kernel can say something useful about. Anything not here is reported
// by number, which is more honest than guessing: the list in the architecture reference is long and
// most of it describes features this system does not enable.
const char *describeExceptionClass(uint64_t esr) {
  switch (exceptionClass(esr)) {
  case kEsrUnknown:
    return "Unknown reason";
  case kEsrTrappedWfx:
    return "Trapped WFI or WFE";
  case kEsrIllegalExecution:
    return "Illegal execution state";
  case kEsrSvcAarch64:
    return "System call";
  case kEsrInstructionAbortLower:
    return "Instruction abort from a lower exception level";
  case kEsrInstructionAbortCurrent:
    return "Instruction abort";
  case kEsrProgramCounterAlignment:
    return "Misaligned program counter";
  case kEsrDataAbortLower:
    return "Data abort from a lower exception level";
  case kEsrDataAbortCurrent:
    return "Data abort";
  case kEsrStackPointerAlignment:
    return "Misaligned stack pointer";
  case kEsrFloatingPoint:
    return "Floating point exception";
  case kEsrBreakpointLower:
  case kEsrBreakpointCurrent:
    return "Breakpoint";
  case kEsrBrk:
    return "Debug breakpoint instruction";
  default:
    return "Unrecognised exception class";
  }
}

bool instructionAbort(uint64_t esr) {
  return (exceptionClass(esr) == kEsrInstructionAbortLower) ||
         (exceptionClass(esr) == kEsrInstructionAbortCurrent);
}

bool isAbort(uint64_t esr) {
  switch (exceptionClass(esr)) {
  case kEsrInstructionAbortLower:
  case kEsrInstructionAbortCurrent:
  case kEsrDataAbortLower:
  case kEsrDataAbortCurrent:
    return true;
  default:
    return false;
  }
}

// The data and instruction fault status code, ESR[5:0]. The four fault types that page tables can
// produce are graded in the top four bits with the translation level in the low two, which is what
// makes a "translation fault at level 0" mean something quite different from one at level 3: the
// first says nothing on the path exists, the last says the page itself does not.
//
// Read as six bits and not, as the imported DesktopRPI decoder did, as two. Masking the type to two
// bits happens to be right for the four table faults and silently misreports everything above them
// -- an external abort would have been announced as an address size fault.
const char *describeFaultStatus(uint64_t esr, unsigned &level) {
  auto status = esr & 0x3f;
  level = status & 3;

  switch (status >> 2) {
  case 0b0000:
    return "address size fault";
  case 0b0001:
    return "translation fault";
  case 0b0010:
    return "access flag fault";
  case 0b0011:
    return "permission fault";
  default:
    break;
  }

  level = 0;
  switch (status) {
  case 0b010000:
    return "synchronous external abort";
  case 0b011000:
    return "synchronous parity or ECC error";
  case 0b100001:
    return "alignment fault";
  case 0b110000:
    return "TLB conflict abort";
  default:
    return "unrecognised fault status";
  }
}

void reportException(uint64_t vector, const TrapFrame *frame) {
  auto esr = frame->errorCode;
  DbgPrintf("%s (vector %llu, class %#llx)", describeExceptionClass(esr), vector,
            exceptionClass(esr));

  if (isAbort(esr)) {
    unsigned level;
    auto status = describeFaultStatus(esr, level);

    // The write-not-read bit only means anything for a data abort. An instruction abort is a fetch,
    // and the bit is not defined for it -- reporting "read access" there is not wrong so much as
    // beside the point, and it reads as though the code had dereferenced the address rather than
    // tried to run it.
    const char *access = instructionAbort(esr)        ? "fetch from"
                         : (esr & kAbortWriteNotRead) ? "write to"
                                                      : "read from";

    DbgPrintf("  %s at level %u, %s %p", status, level, access, frame->faultAddress);
  }
}

// A fault in user mode is the process's problem: report it and destroy the process rather than
// bringing the system down with it. In the kernel the same fault is a kernel bug and there is
// nothing to blame it on, so it panics.
//
// The user half is not written, because there is no user mode on this port yet. It is left as the
// shape to fill in rather than folded into the panic, because which half a fault falls into is the
// question every one of these handlers has to ask, and kernel/arch/x86_64/exception.cpp answers it
// the same way.
void terminateOrPanic(const char *what, TrapFrame *frame) {
  if (fromUserMode(frame)) {
    panic("Fault from user mode, which this port does not have yet", frame);
  }

  panic(what, frame);
}
} // namespace

void exceptionDispatch(uint64_t vector, TrapFrame *frame) {
  // The interrupt protection level the interrupted code was running at, saved where the syndrome
  // is not needed. Nothing restores it yet -- there is no interrupt controller to raise it -- but
  // the field has to be written before anything reads it.
  auto entryIrql = getIrql();

  switch (static_cast<ExceptionVector>(vector)) {
  case ExceptionVector::kCurrentSynchronous:
  case ExceptionVector::kLowerSynchronous:
    reportException(vector, frame);
    terminateOrPanic(describeExceptionClass(frame->errorCode), frame);

  case ExceptionVector::kCurrentIrq:
  case ExceptionVector::kLowerIrq:
    // Nothing can deliver one: the GIC is not brought up, and every interrupt source it would route
    // is still masked at reset. Arriving here means something else enabled one.
    panic("Interrupt taken before the interrupt controller exists", frame);

  case ExceptionVector::kCurrentFiq:
  case ExceptionVector::kLowerFiq:
    panic("Fast interrupt taken before the interrupt controller exists", frame);

  case ExceptionVector::kCurrentSerror:
  case ExceptionVector::kLowerSerror:
    // Asynchronous, so the frame points at whatever was running rather than at the access that
    // caused it. Usually an external abort on a write that had already been retired.
    reportException(vector, frame);
    panic("System error", frame);

  // The kernel runs on SP_EL1, so an exception taken on SP_EL0 means SPSel was cleared, which
  // nothing does. Reported separately because the frame it arrives on is not one to trust.
  case ExceptionVector::kCurrentSpelZeroSynchronous:
  case ExceptionVector::kCurrentSpelZeroIrq:
  case ExceptionVector::kCurrentSpelZeroFiq:
  case ExceptionVector::kCurrentSpelZeroSerror:
    panic("Exception taken on the wrong stack pointer", frame);

  case ExceptionVector::kLowerAarch32Synchronous:
  case ExceptionVector::kLowerAarch32Irq:
  case ExceptionVector::kLowerAarch32Fiq:
  case ExceptionVector::kLowerAarch32Serror:
    panic("Exception from AArch32, which this system never enters", frame);
  }

  panic("Exception from outside the vector table", frame);
}

namespace boot {
void initializeExceptionHandling() {
  // start.S has already pointed VBAR_EL1 here, so that a fault during the rest of boot is reported
  // rather than silently resetting. Setting it again is what makes this function mean what its name
  // says rather than being a comment about somewhere else.
  asm volatile("msr vbar_el1, %0\n"
               "isb" ::"r"(&exceptionVectors));

  // Unmask system errors. IRQs stay masked until there is an interrupt controller to have raised
  // them; SError is a report about memory that has already gone wrong, and losing it buys nothing.
  asm volatile("msr daifclr, #4" ::: "memory");
}
} // namespace boot
} // namespace desktop::kernel

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Exception support
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/context.h>
#include <arch/exception.h>
#include <arch/gic.h>
#include <arch/interrupt_controller.h>
#include <cstdio>
#include <kernel/address_space.h>
#include <kernel/boot.h>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/memory.h>
#include <kernel/process.h>
#include <kernel/processor.h>

namespace desktop::kernel {
namespace {

// Exception classes we can describe. Others are reported by number: most of the architecture's list
// covers features this system does not enable.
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
  case kEsrSoftwareStepLower:
    return "Software step";
  case kEsrWatchpointLower:
    return "Watchpoint";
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

// The data and instruction fault status code, ESR[5:0], read as six bits. The four page table fault
// types are in the top four bits and the translation level in the low two, so a translation fault
// at level 0 (no path exists) means something quite different from one at level 3 (the page itself
// is missing). Codes above the table faults, such as external aborts, need all six bits.
//
// The four page table fault types are named because two of them are faults the address space can
// resolve, and the log message is not their only reader.
constexpr uint64_t kFaultAddressSize = 0b0000;
constexpr uint64_t kFaultTranslation = 0b0001;
constexpr uint64_t kFaultAccessFlag = 0b0010;
constexpr uint64_t kFaultPermission = 0b0011;

constexpr uint64_t faultType(uint64_t esr) { return (esr & 0x3f) >> 2; }

// The whole six-bit status of an alignment fault, which is not one of the table fault types.
constexpr uint64_t kFaultAlignment = 0b100001;

const char *describeFaultStatus(uint64_t esr, unsigned &level) {
  auto status = esr & 0x3f;
  level = status & 3;

  switch (status >> 2) {
  case kFaultAddressSize:
    return "address size fault";
  case kFaultTranslation:
    return "translation fault";
  case kFaultAccessFlag:
    return "access flag fault";
  case kFaultPermission:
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
  DbgPrintf("%s (vector %lu, class %#lx)", describeExceptionClass(esr), vector,
            exceptionClass(esr));

  if (isAbort(esr)) {
    unsigned level;
    auto status = describeFaultStatus(esr, level);

    // The write-not-read bit is only defined for data aborts. An instruction abort is a fetch, and
    // calling it a read would suggest the code dereferenced the address rather than tried to
    // execute it.
    const char *access = instructionAbort(esr)        ? "fetch from"
                         : (esr & kAbortWriteNotRead) ? "write to"
                                                      : "read from";

    DbgPrintf("  %s at level %u, %s %p", status, level, access,
              reinterpret_cast<void *>(frame->faultAddress));
  }
}

// What an exception class other than an abort or a system call is to the thread's handlers. The
// classes EL0 can raise that are not named are instructions it may not run, such as a trapped
// system register access.
ExceptionType exceptionTypeOf(uint64_t esr) {
  switch (exceptionClass(esr)) {
  case kEsrBrk:
  case kEsrBreakpointLower:
  case kEsrWatchpointLower:
    return ExceptionType::kBreakpoint;
  case kEsrSoftwareStepLower:
    return ExceptionType::kSingleStep;
  case kEsrFloatingPoint:
    return ExceptionType::kArithmetic;
  case kEsrProgramCounterAlignment:
  case kEsrStackPointerAlignment:
    return ExceptionType::kAlignment;
  default:
    return ExceptionType::kUndefinedInstruction;
  }
}

// A fault in user mode is the process's problem: it is offered to the process's exception handlers
// (see kernel/exceptions.md), and if none resumes the thread, reported and the process ended rather
// than the system. In the kernel the same fault is a kernel bug, so it panics.
//
// The whole process ends, not just the faulting thread, for the reason given in
// kernel/arch/x86_64/exception.cpp: what the fault leaves inconsistent is shared.
void terminateOrPanic(const char *what, uint64_t vector, TrapFrame *frame) {
  if (fromUserMode(frame)) {
    ExceptionReport report{};
    report.type = exceptionTypeOf(frame->errorCode);
    report.pc = frame->elr;
    report.syndrome = frame->errorCode;

    // FAR_EL1 holds the misaligned program counter for that fault, and is unknown for the others.
    if (exceptionClass(frame->errorCode) == kEsrProgramCounterAlignment) {
      report.address = frame->faultAddress;
    }

    if (currentThread()->raiseException(report)) {
      return;
    }

    reportException(vector, frame);

    // Named like a page fault's pc, for the same reason; see pageFaultHandler.
    char where[kVmarLabelLength + 32];
    currentProcess()->addressSpace().describe(frame->elr, where, sizeof(where));

    reportPrintf("%s in process %llu (%s) at pc %p%s (syndrome %lx)", what,
                 static_cast<unsigned long long>(currentProcess()->getId()),
                 currentProcess()->getImageName().c_str(), reinterpret_cast<void *>(frame->elr),
                 where, frame->errorCode);

    currentProcess()->exit(exceptionExitCode(report));
    terminateCurrentThread();
  }

  reportException(vector, frame);
  panic(what, frame);
}

// Whether the address space might resolve this fault. A translation fault is a missing page, which
// is how pages inside a reservation are produced; a permission fault on a write may be a
// copy-on-write page. Anything else (address size, access flag, external abort, alignment) is an
// access no mapping permits, or memory that has already gone wrong.
//
// The write-not-read bit is only defined for data aborts, so a permission fault on a fetch is
// treated as a fetch rather than reading bit 6.
bool resolvable(uint64_t esr) {
  switch (faultType(esr)) {
  case kFaultTranslation:
    return true;

  case kFaultPermission:
    return !instructionAbort(esr) && (esr & kAbortWriteNotRead);

  default:
    return false;
  }
}
} // namespace

// Asks the address space to resolve the fault; only faults it declines are failures, since a
// missing page inside a reservation is the normal case.
//
// Unlike x86-64, there is no fault address register to read before it is overwritten: the vector
// entry already saved FAR_EL1 into the frame.
void pageFaultHandler(TrapFrame *frame) {
  auto esr = frame->errorCode;
  auto address = frame->faultAddress;

  auto *pointer = reinterpret_cast<void *>(address);

  auto fetch = instructionAbort(esr);
  auto write = !fetch && (esr & kAbortWriteNotRead);

  // Why the address space refused, when a pager's failure is the reason.
  auto refusal = SystemCallError::kFault;

  if (fromUserMode(frame) && resolvable(esr) && (address < kUserAddressLimit)) {
    // Exceptions must not leave the fault handler: nothing catches them on the way out, and
    // unwinding into an EL0 program counter with no unwind information would reach std::terminate
    // and bring the system down over one process running out of memory.
    try {
      auto result = currentProcess()->addressSpace().fault(pointer, write, fetch);
      if (result.resolved) {
        return;
      }
      refusal = result.error;
    } catch (const std::exception &e) {
      reportPrintf("Page fault in process %llu at %p could not be resolved: %s",
                   static_cast<unsigned long long>(currentProcess()->getId()), pointer, e.what());
    }
  }

  unsigned level;
  auto status = describeFaultStatus(esr, level);

  // Offered to the process's exception handlers first; see terminateOrPanic.
  //
  // The report names what the address and the faulting instruction belong to, since a bare pc in a
  // library, or an address in a stack, says nothing without the process's layout.
  // tools/faults.py reads it; see library/loader.md.
  if (fromUserMode(frame)) {
    ExceptionReport exception{};
    exception.type =
        ((esr & 0x3f) == kFaultAlignment) ? ExceptionType::kAlignment : ExceptionType::kPageFault;
    exception.access = fetch   ? ExceptionAccess::kFetch
                       : write ? ExceptionAccess::kWrite
                               : ExceptionAccess::kRead;
    exception.pc = frame->elr;
    exception.address = address;
    exception.syndrome = esr;

    // A permission fault, or a mapping refusing the access, is a mapped address. Any other
    // refusal than a plain bad address is a pager's answer for the page.
    if ((faultType(esr) == kFaultPermission) || (refusal == SystemCallError::kAccessDenied)) {
      exception.flags = kExceptionMapped;
    } else if ((refusal != SystemCallError::kFault) && (refusal != SystemCallError::kSuccess)) {
      exception.flags = kExceptionMapped;
      exception.pagerError = static_cast<int32_t>(refusal);
    }

    // A copy that reports what it could not read goes on where it said to; see
    // exceptionSetRecovery.
    if (exception.pagerError && (exception.access != ExceptionAccess::kFetch)) {
      if (auto recovery = currentProcess()->faultRecovery(frame->elr)) {
        frame->elr = recovery;
        frame->x[0] = static_cast<uint64_t>(refusal);
        frame->x[1] = address;
        return;
      }
    }

    if (currentThread()->raiseException(exception)) {
      return;
    }

    char touched[kVmarLabelLength + 32];
    char where[kVmarLabelLength + 32];
    currentProcess()->addressSpace().describe(address, touched, sizeof(touched));
    currentProcess()->addressSpace().describe(frame->elr, where, sizeof(where));

    reportPrintf("Page fault in process %llu (%s) at %p%s (pc %p%s, %s at level %u, %s)",
                 static_cast<unsigned long long>(currentProcess()->getId()),
                 currentProcess()->getImageName().c_str(), pointer, touched,
                 reinterpret_cast<void *>(frame->elr), where, status, level,
                 fetch ? "fetch" : (write ? "write" : "read"));

    currentProcess()->exit(exceptionExitCode(exception));
    terminateCurrentThread();
  }

  // Keep the fault details in the reason; panic output overwrites earlier console text.
  char message[128];
  snprintf(message, sizeof(message), "Page fault at %p (%s at level %u, syndrome %lx)", pointer,
           status, level, esr);
  panic(message, frame);
}

uint64_t exceptionDispatch(uint64_t vector, TrapFrame *frame) {
  switch (static_cast<ExceptionVector>(vector)) {
  // A synchronous exception can be several things sharing one vector, distinguished by ESR_EL1. The
  // entry stubs have 32 instructions, not enough to decide anything, so it is decided here.
  case ExceptionVector::kCurrentSynchronous:
  case ExceptionVector::kLowerSynchronous:
    // Re-enable interrupts first. Taking an exception sets PSTATE.I regardless of the priority
    // mask, but a synchronous exception continues the interrupted code: what runs below is a system
    // call or fault resolution, which can block, allocate and reschedule. A wait issued with
    // PSTATE.I set is never descheduled: the software-generated interrupt it raises on itself is
    // not delivered until the return to EL0, by which point the wait has reported a timeout it
    // never took.
    //
    // The x86-64 port does the same by giving int 0x80 a trap gate and by the sti at the top of its
    // page fault handler. ESR_EL1 and FAR_EL1 are already saved in the frame, so a nested exception
    // cannot lose them.
    asm volatile("msr daifclr, #2" ::: "memory");

    switch (exceptionClass(frame->errorCode)) {
    // Only from EL0. The kernel never executes svc, so one taken at EL1 means execution has gone
    // somewhere it should not.
    case kEsrSvcAarch64:
      if (fromUserMode(frame)) {
        systemCallHandler(frame);
        return 0;
      }

      break;

    case kEsrInstructionAbortLower:
    case kEsrInstructionAbortCurrent:
    case kEsrDataAbortLower:
    case kEsrDataAbortCurrent:
      pageFaultHandler(frame);
      return 0;

    default:
      break;
    }

    terminateOrPanic(describeExceptionClass(frame->errorCode), vector, frame);
    return 0;

  case ExceptionVector::kCurrentIrq:
  case ExceptionVector::kLowerIrq:
    return dispatchInterrupt(frame);

  case ExceptionVector::kCurrentFiq:
  case ExceptionVector::kLowerFiq:
    panic("Fast interrupt taken before the interrupt controller exists", frame);

  case ExceptionVector::kCurrentSerror:
  case ExceptionVector::kLowerSerror:
    // Asynchronous, so the frame points at whatever was running rather than at the access that
    // caused it. Usually an external abort on an already retired write.
    reportException(vector, frame);
    panic("System error", frame);

  // The kernel runs on SP_EL1, so an exception taken on SP_EL0 means SPSel was cleared, which
  // nothing does. Reported separately because the frame cannot be trusted.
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
  // start.S already set VBAR_EL1 so faults during early boot are reported rather than silently
  // resetting. Setting it again here keeps this function correct on its own.
  asm volatile("msr vbar_el1, %0\n"
               "isb" ::"r"(&exceptionVectors));

  // The interrupt protection level lives in a GIC system register, and no lock may be taken until
  // it holds a valid value.
  initializeInterruptProtection();

  // Debug exceptions other than brk stay disabled while the OS lock is set, which it is out of
  // reset, so single-stepping a thread would do nothing. MDSCR_EL1 starts clear, so nothing steps
  // until the trap return arms it for a thread; see exceptionReturn in vectors.S.
  asm volatile("msr mdscr_el1, xzr\n"
               "msr oslar_el1, xzr\n"
               "isb" ::
                   : "memory");

  // Unmask SError. IRQs stay masked until there is an interrupt controller to raise them; an SError
  // reports memory that has already gone wrong, and masking it gains nothing.
  asm volatile("msr daifclr, #4" ::: "memory");
}
} // namespace boot
} // namespace desktop::kernel

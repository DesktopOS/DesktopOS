/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Exception support
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/context.h>
#include <arch/exception.h>
#include <arch/gic.h>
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
// The four fault types page tables produce, as the top four bits of the status code. Named because
// two of them are questions the address space can answer and the printout is not the only reader.
constexpr uint64_t kFaultAddressSize = 0b0000;
constexpr uint64_t kFaultTranslation = 0b0001;
constexpr uint64_t kFaultAccessFlag = 0b0010;
constexpr uint64_t kFaultPermission = 0b0011;

constexpr uint64_t faultType(uint64_t esr) { return (esr & 0x3f) >> 2; }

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

    // The write-not-read bit only means anything for a data abort. An instruction abort is a fetch,
    // and the bit is not defined for it -- reporting "read access" there is not wrong so much as
    // beside the point, and it reads as though the code had dereferenced the address rather than
    // tried to run it.
    const char *access = instructionAbort(esr)        ? "fetch from"
                         : (esr & kAbortWriteNotRead) ? "write to"
                                                      : "read from";

    DbgPrintf("  %s at level %u, %s %p", status, level, access,
              reinterpret_cast<void *>(frame->faultAddress));
  }
}

// A fault in user mode is the process's problem: report it and destroy the process rather than
// bringing the system down with it. In the kernel the same fault is a kernel bug and there is
// nothing to blame it on, so it panics.
//
// The process and not only the faulting thread, for the reason kernel/arch/x86_64/exception.cpp
// gives: what a fault leaves unreasonable is shared.
void terminateOrPanic(const char *what, TrapFrame *frame) {
  if (fromUserMode(frame)) {
    DbgPrintf("%s in process %u (%s) at %p (syndrome %lx)", what, currentProcess()->getId(),
              currentProcess()->getImageName().c_str(), reinterpret_cast<void *>(frame->elr),
              frame->errorCode);

    currentProcess()->exit(-1);
    terminateCurrentThread();
  }

  panic(what, frame);
}

// Whether the address space could have an answer to this. A translation fault is a page that is not
// there, which inside a reservation is where a page comes from; a permission fault on a write is a
// copy-on-write page reaching the write it has been waiting for. Anything else -- an address size
// fault, an access flag fault, an external abort, an alignment fault -- describes an access no
// mapping would have permitted, or memory that has already gone wrong.
//
// The write-not-read bit is only defined for a data abort, so a permission fault on a fetch is
// asked about as a fetch rather than having bit 6 read for an answer it does not carry.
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

// Where a page comes from. The address space is asked first, and only what it declines is a
// failure -- a missing page inside a reservation is the ordinary case, not the exceptional one.
//
// Unlike the x86-64 counterpart there is no faulting-address register to read before anything else
// can overwrite it: FAR_EL1 was saved into the frame by the vector entry, so this can take its
// time.
void pageFaultHandler(TrapFrame *frame) {
  auto esr = frame->errorCode;
  auto address = frame->faultAddress;

  auto *pointer = reinterpret_cast<void *>(address);

  auto fetch = instructionAbort(esr);
  auto write = !fetch && (esr & kAbortWriteNotRead);

  if (fromUserMode(frame) && resolvable(esr) && (address < kUserAddressLimit)) {
    // The exceptions stop here. Nothing catches on the way out of an exception handler, so one
    // leaving would unwind into an EL0 program counter with no unwind information and reach
    // std::terminate -- taking the system down over a process that ran out of memory.
    try {
      auto result = currentProcess()->addressSpace().fault(pointer, write, fetch);
      if (result.resolved) {
        return;
      }
    } catch (const std::exception &e) {
      DbgPrintf("Page fault in process %u at %p could not be resolved: %s",
                currentProcess()->getId(), pointer, e.what());
    }
  }

  unsigned level;
  auto status = describeFaultStatus(esr, level);

  if (fromUserMode(frame)) {
    DbgPrintf("Page fault in process %u (%s) at %p (pc %p, %s at level %u, %s)",
              currentProcess()->getId(), currentProcess()->getImageName().c_str(), pointer,
              reinterpret_cast<void *>(frame->elr), status, level,
              fetch ? "fetch" : (write ? "write" : "read"));

    currentProcess()->exit(-1);
    terminateCurrentThread();
  }

  // In the panic message rather than a line ahead of it: consolePanicBegin clears the screen, so
  // anything reported here is gone on a machine whose only output is that screen.
  char message[128];
  snprintf(message, sizeof(message), "Page fault at %p (%s at level %u, syndrome %lx)", pointer,
           status, level, esr);
  panic(message, frame);
}

uint64_t exceptionDispatch(uint64_t vector, TrapFrame *frame) {
  switch (static_cast<ExceptionVector>(vector)) {
  // A synchronous exception is three different things wearing one vector, and ESR_EL1 is what tells
  // them apart. The entry stubs cannot ask -- thirty-two instructions is not enough to save a frame
  // in, let alone decide anything -- so the question is asked here.
  case ExceptionVector::kCurrentSynchronous:
  case ExceptionVector::kLowerSynchronous:
    // Interrupts come back on first, and this is not a detail. Taking an exception sets PSTATE.I
    // whatever the priority mask says, and a synchronous exception is a continuation of the
    // interrupted code rather than something that interrupted it: what runs below is a system call
    // or a fault being resolved, both of which block, allocate, and ask the scheduler to choose
    // again. A wait that asks from behind a closed PSTATE.I is never descheduled -- the software
    // generated interrupt it raises on itself is not delivered until the return to EL0, by which
    // time the wait has already given up and reported a timeout it never took.
    //
    // The x86-64 port says the same thing by giving int 0x80 a trap gate rather than an interrupt
    // gate, and by the sti at the top of its page fault handler. Everything ESR_EL1 and FAR_EL1 had
    // to say is in the frame by now, so there is nothing left for a nested exception to overwrite.
    asm volatile("msr daifclr, #2" ::: "memory");

    switch (exceptionClass(frame->errorCode)) {
    // Only from EL0. Nothing in the kernel executes svc, so one taken at EL1 is not a call being
    // made but an instruction stream that has gone somewhere it should not be.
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

    reportException(vector, frame);
    terminateOrPanic(describeExceptionClass(frame->errorCode), frame);

  case ExceptionVector::kCurrentIrq:
  case ExceptionVector::kLowerIrq:
    return dispatchInterrupt(frame);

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

  // The interrupt protection level lives in a GIC system register, and nothing may take a lock
  // until it holds something sensible.
  initializeInterruptProtection();

  // Unmask system errors. IRQs stay masked until there is an interrupt controller to have raised
  // them; SError is a report about memory that has already gone wrong, and losing it buys nothing.
  asm volatile("msr daifclr, #4" ::: "memory");
}
} // namespace boot
} // namespace desktop::kernel

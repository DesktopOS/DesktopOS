/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Exception support
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/apic.h>
#include <arch/context.h>
#include <arch/descriptor.h>
#include <arch/exception.h>
#include <arch/msr.h>
#include <cstdio>
#include <kernel/address_space.h>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/process.h>
#include <kernel/processor.h>

namespace desktop::kernel {

// A fault in ring three is the process's problem: it is offered to the process's exception
// handlers (see kernel/exceptions.md), and if none resumes the thread, reported and the process
// ended rather than the system. In ring zero the same fault is a kernel bug, so it panics.
//
// The whole process ends, not just the faulting thread. A thread that dies mid-operation leaves the
// rest of the process holding whatever state it was changing, with no way to know, and state shared
// between threads is exactly what a fault leaves inconsistent.
//
// pageFaultHandler does the same, and every exception a program can raise needs it, since programs
// choose their threads' entry points and stacks.
static void terminateOrPanic(const char *what, TrapFrame *frame, ExceptionType type,
                             unsigned vector, uint32_t detail) {
  if (frame->cs & 3) {
    // These arrive through interrupt gates, so interrupts are off. Ending a process wakes threads
    // and asks other processors to reschedule, and waiting for a handler blocks, both of which need
    // interrupts on; the fault is already recorded and nothing below reads cr2.
    asm volatile("sti");

    ExceptionReport report{};
    report.type = type;
    report.pc = frame->rip;
    report.syndrome = (uint64_t{vector} << 32) | detail;
    if (currentThread()->raiseException(report)) {
      return;
    }

    // Named like a page fault's rip, for the same reason; see pageFaultHandler.
    char where[kVmarLabelLength + 32];
    currentProcess()->addressSpace().describe(frame->rip, where, sizeof(where));

    reportPrintf("%s in process %llu (%s) at rip %p%s (error %x)", what,
                 static_cast<unsigned long long>(currentProcess()->getId()),
                 currentProcess()->getImageName().c_str(), reinterpret_cast<void *>(frame->rip),
                 where, detail);

    currentProcess()->exit(exceptionExitCode(report));
    terminateCurrentThread();
  }

  panic(what, frame);
}

// The exceptions that carry an error code report it; the others report zero.
static uint32_t errorOf(const TrapFrame *frame) { return static_cast<uint32_t>(frame->errorCode); }

// The handlers listed in arch/traps.inc have C linkage: the kernel.S entry stubs are generated from
// the same list, and assembly cannot use mangled names.
extern "C" void alignmentCheckHandler(TrapFrame *frame) {
  terminateOrPanic("Alignment check exception", frame, ExceptionType::kAlignment, 0x11,
                   errorOf(frame));
}

extern "C" void boundRangeExceededHandler(TrapFrame *frame) {
  panic("Bound range exceeded exception", frame);
}

// int3, which ring three may raise: its gate's privilege level is three (see arch/traps.inc).
extern "C" void breakpointHandler(TrapFrame *frame) {
  terminateOrPanic("Breakpoint exception", frame, ExceptionType::kBreakpoint, 0x03, 0);
}

// A single step, the only debug exception ring three can cause: the trap flag is an ordinary flag
// that popf or threadWriteState sets. The kernel uses no debug registers, and every way into the
// kernel clears the trap flag, so from ring zero this is a bug.
//
// DR6 accumulates: the processor sets its status bits and never clears them, so it is read into the
// report and reset here for the next exception to be read alone.
extern "C" void debugHandler(TrapFrame *frame) {
  uint64_t status;
  asm volatile("mov %%dr6, %0" : "=r"(status));
  asm volatile("mov %0, %%dr6" ::"r"(uint64_t{0xffff0ff0}));
  terminateOrPanic("Debug exception", frame, ExceptionType::kSingleStep, 0x01,
                   static_cast<uint32_t>(status));
}

extern "C" void deviceNotAvailableHandler(TrapFrame *frame) {
  panic("Device not available exception", frame);
}

extern "C" void divideErrorHandler(TrapFrame *frame) {
  terminateOrPanic("Divide error exception", frame, ExceptionType::kArithmetic, 0x00, 0);
}

// A kernel stack overflow arrives here rather than as a page fault: the page fault on the guard
// page below the stack cannot push its frame onto that stack, which faults again, and the double
// fault runs on a stack of its own (IST 1). So a stack pointer in the guard page is named as an
// overflow, with the thread whose stack it was. So is one at the page's end, where the stack is
// exactly full: a push or call faults before it moves the stack pointer.
extern "C" void doubleFaultHandler(TrapFrame *frame) {
  auto *thread = currentThread();
  if (thread && !(frame->cs & 3)) {
    auto bottom =
        reinterpret_cast<uintptr_t>(thread->kernelStackTop()) - Thread::kernelStackBytes();
    if ((frame->rsp <= bottom) && (frame->rsp >= bottom - kPageSize)) {
      // Static, since this stack is small and the panic never returns.
      static char message[224];
      char name[kThreadNameSize];
      thread->copyNameUnlocked(name);
      auto *process = thread->process();
      snprintf(message, sizeof(message),
               "Kernel stack overflow: thread %llu (%s) of process %llu (%s) ran past its %zu KB "
               "kernel stack (a double fault with the stack pointer at its guard page)",
               static_cast<unsigned long long>(thread->getId()), name[0] ? name : "unnamed",
               static_cast<unsigned long long>(process->getId()), process->getImageName().c_str(),
               Thread::kernelStackBytes() / 1024);
      panic(message, frame);
    }
  }

  panic("Double fault exception", frame);
}

extern "C" void generalProtectionHandler(TrapFrame *frame) {
  if (recoverMsrRead(frame)) {
    return;
  }
  terminateOrPanic("General protection exception", frame, ExceptionType::kGeneral, 0x0d,
                   errorOf(frame));
}

extern "C" void invalidOpcodeHandler(TrapFrame *frame) {
  terminateOrPanic("Invalid opcode exception", frame, ExceptionType::kUndefinedInstruction, 0x06,
                   0);
}

extern "C" void invalidTssHandler(TrapFrame *frame) { panic("Invalid TSS exception", frame); }

extern "C" void machineCheckHandler(TrapFrame *frame) {
  panic("Machine check exception", frame, PanicKind::kMachineCheck);
}

void nmiHandler(TrapFrame *frame) {
  if (PanicInProgress) {
    capturePanicIpiState(frame);
    for (;;) {
      asm("hlt");
    }
  }

  panic("Non-maskable interrupt", frame);
}

extern "C" void overflowHandler(TrapFrame *frame) {
  terminateOrPanic("Overflow exception", frame, ExceptionType::kArithmetic, 0x04, 0);
}

extern "C" void segmentNotPresentHandler(TrapFrame *frame) {
  terminateOrPanic("Segment not present", frame, ExceptionType::kGeneral, 0x0b, errorOf(frame));
}

extern "C" void simdFloatingPointExceptionHandler(TrapFrame *frame) {
  terminateOrPanic("SIMD floating point exception", frame, ExceptionType::kArithmetic, 0x13, 0);
}

extern "C" void stackFaultHandler(TrapFrame *frame) {
  terminateOrPanic("Stack fault exception", frame, ExceptionType::kGeneral, 0x0c, errorOf(frame));
}

void terminateHandler() {
  static int tried_throw = 0;
  try {
    if (!tried_throw++) {
      throw;
    }
  } catch (const std::exception &e) {
    panic(e.what());
  }

  panic("An unexpected exception has occurred");
}

// One stub serves every vector without a handler, so the vector is not passed and must be read from
// the controller. The in-service registers show what it delivered and awaits end-of-interrupt for,
// and the highest set bit is what is being serviced. A spurious interrupt or an exception sets
// none, so if nothing is in service the trap came from the processor or from outside the local
// APIC.
void unexpectedTrapHandler(TrapFrame *frame) {
  int vector = -1;

  for (int word = 7; (word >= 0) && (vector < 0); --word) {
    auto bits = readApicRegister(
        static_cast<ApicRegister>(static_cast<unsigned>(ApicRegister::kInService) + (word * 0x10)));

    for (int bit = 31; bit >= 0; --bit) {
      if (bits & (uint32_t{1} << bit)) {
        vector = (word * 32) + bit;
        break;
      }
    }
  }

  char message[64];
  if (vector < 0) {
    snprintf(message, sizeof(message), "Unexpected trap, nothing in service");
  } else {
    snprintf(message, sizeof(message), "Unexpected trap, vector %x", vector);
  }

  panic(message, frame);
}

extern "C" void virtualizationExceptionHandler(TrapFrame *frame) {
  panic("Virtualization exception", frame);
}

extern "C" void x87FpuFloatingPointErrorHandler(TrapFrame *frame) {
  terminateOrPanic("X87 FPU floating point error", frame, ExceptionType::kArithmetic, 0x10, 0);
}
} // namespace desktop::kernel

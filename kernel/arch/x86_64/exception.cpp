/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Exception support
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/apic.h>
#include <arch/context.h>
#include <arch/descriptor.h>
#include <arch/exception.h>
#include <cstdio>
#include <kernel/address_space.h>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/processor.h>

namespace desktop::kernel {

// A fault in ring three is the process's problem: report it and end the process rather than the
// system. In ring zero the same fault is a kernel bug, so it panics.
//
// The whole process ends, not just the faulting thread. A thread that dies mid-operation leaves the
// rest of the process holding whatever state it was changing, with no way to know, and state shared
// between threads is exactly what a fault leaves inconsistent.
//
// pageFaultHandler does the same, and every exception a program can raise needs it, since programs
// choose their threads' entry points and stacks.
static void terminateOrPanic(const char *what, TrapFrame *frame) {
  if (frame->cs & 3) {
    // These arrive through interrupt gates, so interrupts are off. Ending a process wakes threads
    // and asks other processors to reschedule, which needs interrupts on; the fault is already
    // recorded and nothing below reads cr2.
    asm volatile("sti");

    // Named like a page fault's rip, for the same reason; see pageFaultHandler.
    char where[kVmarLabelLength + 32];
    currentProcess()->addressSpace().describe(frame->rip, where, sizeof(where));

    reportPrintf("%s in process %llu (%s) at rip %p%s (error %lx)", what,
                 static_cast<unsigned long long>(currentProcess()->getId()),
                 currentProcess()->getImageName().c_str(), reinterpret_cast<void *>(frame->rip),
                 where, frame->errorCode);

    currentProcess()->exit(-1);
    terminateCurrentThread();
  }

  panic(what, frame);
}

// The handlers listed in arch/traps.inc have C linkage: the kernel.S entry stubs are generated from
// the same list, and assembly cannot use mangled names.
extern "C" void alignmentCheckHandler(TrapFrame *frame) {
  terminateOrPanic("Alignment check exception", frame);
}

extern "C" void boundRangeExceededHandler(TrapFrame *frame) {
  panic("Bound range exceeded exception", frame);
}

// int3, which ring three may raise: its gate's privilege level is three (see arch/traps.inc).
extern "C" void breakpointHandler(TrapFrame *frame) {
  terminateOrPanic("Breakpoint exception", frame);
}

// A single step, the only debug exception ring three can cause: the trap flag is an ordinary flag
// that popf sets. The kernel uses no debug registers, and every way into the kernel clears the trap
// flag, so from ring zero this is a bug.
//
// DR6 accumulates: the processor sets its status bits and never clears them, so it is reset here
// for the next exception to be read alone.
extern "C" void debugHandler(TrapFrame *frame) {
  asm volatile("mov %0, %%dr6" ::"r"(uint64_t{0xffff0ff0}));
  terminateOrPanic("Debug exception", frame);
}

extern "C" void deviceNotAvailableHandler(TrapFrame *frame) {
  panic("Device not available exception", frame);
}

extern "C" void divideErrorHandler(TrapFrame *frame) {
  terminateOrPanic("Divide error exception", frame);
}

extern "C" void doubleFaultHandler(TrapFrame *frame) { panic("Double fault exception", frame); }

extern "C" void generalProtectionHandler(TrapFrame *frame) {
  terminateOrPanic("General protection exception", frame);
}

extern "C" void invalidOpcodeHandler(TrapFrame *frame) {
  terminateOrPanic("Invalid opcode exception", frame);
}

extern "C" void invalidTssHandler(TrapFrame *frame) { panic("Invalid TSS exception", frame); }

extern "C" void machineCheckHandler(TrapFrame *frame) { panic("Machine check exception", frame); }

void nmiHandler(TrapFrame *frame) {
  if (PanicInProgress) {
#ifdef DBG
    capturePanicIpiState(frame);
#endif
    for (;;) {
      asm("hlt");
    }
  }

  panic("Non-maskable interrupt", frame);
}

extern "C" void overflowHandler(TrapFrame *frame) { terminateOrPanic("Overflow exception", frame); }

extern "C" void segmentNotPresentHandler(TrapFrame *frame) {
  terminateOrPanic("Segment not present", frame);
}

extern "C" void simdFloatingPointExceptionHandler(TrapFrame *frame) {
  terminateOrPanic("SIMD floating point exception", frame);
}

extern "C" void stackFaultHandler(TrapFrame *frame) {
  terminateOrPanic("Stack fault exception", frame);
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
  terminateOrPanic("X87 FPU floating point error", frame);
}
} // namespace desktop::kernel

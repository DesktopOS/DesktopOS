/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Exception support
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/kernel.h>

namespace desktop::kernel {

// A fault in ring three is the process's problem: report it and destroy the thread rather than
// bringing the system down with it. In ring zero the same fault is a kernel bug and there is
// nothing to blame it on, so it panics.
//
// This is what pageFaultHandler does, and every exception a program can raise for itself needs it
// too now that a program chooses its own threads' entry points and stacks.
static void terminateOrPanic(const char *what, TrapFrame *frame) {
  if (frame->cs & 3) {
    DbgPrintf("%s in process %u (%s) at rip %p (error %lx)", what,
              currentPcb()->currentProcess->getId(),
              currentPcb()->currentProcess->getImageName().c_str(), frame->rip, frame->errorCode);

    terminateCurrentThread();
  }

  panic(what, frame);
}

void alignmentCheckHandler(TrapFrame *frame) {
  terminateOrPanic("Alignment check exception", frame);
}

void boundRangeExceededHandler(TrapFrame *frame) { panic("Bound range exceeded exception", frame); }

void breakpointHandler(TrapFrame *frame) { panic("Breakpoint exception", frame); }

void debugHandler(TrapFrame *frame) { panic("Debug exception", frame); }

void deviceNotAvailableHandler(TrapFrame *frame) { panic("Device not available exception", frame); }

void divideErrorHandler(TrapFrame *frame) { terminateOrPanic("Divide error exception", frame); }

void doubleFaultHandler(TrapFrame *frame) { panic("Double fault exception", frame); }

void generalProtectionHandler(TrapFrame *frame) {
  terminateOrPanic("General protection exception", frame);
}

void invalidOpcodeHandler(TrapFrame *frame) { terminateOrPanic("Invalid opcode exception", frame); }

void invalidTssHandler(TrapFrame *frame) { panic("Invalid TSS exception", frame); }

void machineCheckHandler(TrapFrame *frame) { panic("Machine check exception", frame); }

void nmiHandler(TrapFrame *frame) {
  if (PanicInProgress) {
    for (;;) {
      asm("hlt");
    }
  }

  panic("Non-maskable interrupt", frame);
}

void overflowHandler(TrapFrame *frame) { terminateOrPanic("Overflow exception", frame); }

void segmentNotPresentHandler(TrapFrame *frame) { terminateOrPanic("Segment not present", frame); }

void simdFloatingPointExceptionHandler(TrapFrame *frame) {
  terminateOrPanic("SIMD floating point exception", frame);
}

void stackFaultHandler(TrapFrame *frame) { terminateOrPanic("Stack fault exception", frame); }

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

void unexpectedTrapHandler(TrapFrame *frame) { panic("Unexpected trap", frame); }

void virtualizationExceptionHandler(TrapFrame *frame) { panic("Virtualization exception", frame); }

void x87FpuFloatingPointErrorHandler(TrapFrame *frame) {
  terminateOrPanic("X87 FPU floating point error", frame);
}
} // namespace desktop::kernel

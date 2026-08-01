/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Exception support
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/kernel.h>

namespace desktop::kernel {

void alignmentCheckHandler(TrapFrame *frame) { panic("Alignment check exception", frame); }

void boundRangeExceededHandler(TrapFrame *frame) { panic("Bound range exceeded exception", frame); }

void breakpointHandler(TrapFrame *frame) { panic("Breakpoint exception", frame); }

void debugHandler(TrapFrame *frame) { panic("Debug exception", frame); }

void deviceNotAvailableHandler(TrapFrame *frame) { panic("Device not available exception", frame); }

void divideErrorHandler(TrapFrame *frame) { panic("Divide error exception", frame); }

void doubleFaultHandler(TrapFrame *frame) { panic("Double fault exception", frame); }

void generalProtectionHandler(TrapFrame *frame) { panic("General protection exception", frame); }

void invalidOpcodeHandler(TrapFrame *frame) { panic("Invalid opcode exception", frame); }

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

void overflowHandler(TrapFrame *frame) { panic("Overflow exception", frame); }

void segmentNotPresentHandler(TrapFrame *frame) { panic("Segment not present", frame); }

void simdFloatingPointExceptionHandler(TrapFrame *frame) {
  panic("SIMD floating point exception", frame);
}

void stackFaultHandler(TrapFrame *frame) { panic("Stack fault exception", frame); }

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
  panic("X87 FPU floating point error", frame);
}
} // namespace desktop::kernel

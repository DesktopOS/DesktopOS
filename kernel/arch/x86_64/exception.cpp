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
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/processor.h>

namespace desktop::kernel {

// A fault in ring three is the process's problem: report it and destroy the process rather than
// bringing the system down with it. In ring zero the same fault is a kernel bug and there is
// nothing to blame it on, so it panics.
//
// The whole process and not only the faulting thread. A thread that has died in the middle of
// whatever it was doing leaves the rest of the process holding whatever it was holding, with no way
// to find out that it should stop; the state a program shares between its threads is exactly the
// state a fault leaves unreasonable.
//
// This is what pageFaultHandler does, and every exception a program can raise for itself needs it
// too now that a program chooses its own threads' entry points and stacks.
static void terminateOrPanic(const char *what, TrapFrame *frame) {
  if (frame->cs & 3) {
    // These arrive through interrupt gates, so the interrupt flag is off. Ending a process wakes
    // threads and asks other processors to reschedule, neither of which can be done from behind a
    // closed interrupt flag; the fault has been recorded by now, and nothing below reads cr2.
    asm volatile("sti");

    DbgPrintf("%s in process %u (%s) at rip %p (error %lx)", what, currentProcess()->getId(),
              currentProcess()->getImageName().c_str(), reinterpret_cast<void *>(frame->rip),
              frame->errorCode);

    currentProcess()->exit(-1);
    terminateCurrentThread();
  }

  panic(what, frame);
}

// The handlers named in arch/traps.inc have C linkage: the entry stubs in kernel.S are generated
// from that same list, and assembly cannot spell a mangled name.
extern "C" void alignmentCheckHandler(TrapFrame *frame) {
  terminateOrPanic("Alignment check exception", frame);
}

extern "C" void boundRangeExceededHandler(TrapFrame *frame) {
  panic("Bound range exceeded exception", frame);
}

extern "C" void breakpointHandler(TrapFrame *frame) { panic("Breakpoint exception", frame); }

extern "C" void debugHandler(TrapFrame *frame) { panic("Debug exception", frame); }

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

// One stub serves every vector the kernel installs no handler at, so the vector is not an argument
// and has to be asked of the controller. The in-service registers name what it has delivered and is
// still waiting to be told the end of; the highest bit set is what is being serviced now. A
// spurious interrupt sets none of them, and neither does an exception, so nothing in service is
// itself the answer: the trap came from the processor or from outside the local controller.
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

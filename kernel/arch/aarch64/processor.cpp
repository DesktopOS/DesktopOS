/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Processor support
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/context.h>
#include <arch/exception.h>
#include <arch/gic.h>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/process.h>
#include <kernel/processor.h>

namespace desktop::kernel {

void cpuRelax() { asm volatile("yield"); }

// ICC_PMR_EL1, the GIC's priority mask, which is what x86's CR8 is: the processor compares an
// arriving interrupt's priority against it and holds anything that does not outrank it.
//
// The inversion is the thing to keep hold of. A GIC priority is more important the lower its number
// and the mask excludes everything numerically greater than or equal to itself, so raising the
// protection level lowers the mask. priorityForIrql in <arch/gic.h> is where that is written down,
// and it is used both here and when an interrupt is given its priority, so the two cannot drift.
//
// Before initializeInterruptController has set ICC_SRE_EL1.SRE these registers are not accessible,
// which is why the controller sets the level itself once they are rather than leaving whatever
// reset put there.
Irql getIrql() {
  uint64_t mask;
  asm volatile("mrs %0, s3_0_c4_c6_0" : "=r"(mask));
  return static_cast<Irql>(static_cast<unsigned>(Irql::kHigh) - (mask >> 4));
}

void setIrql(Irql irql) {
  asm volatile("msr s3_0_c4_c6_0, %0" ::"r"(static_cast<uint64_t>(priorityForIrql(irql)))
               : "memory");

  // Lowering the mask has to let a pending interrupt in before the next instruction runs, and
  // raising it has to keep one out. Neither is guaranteed without this.
  asm volatile("dsb sy\n"
               "isb" ::
                   : "memory");
}

void haltForever() {
  for (;;) {
    asm volatile("msr daifset, #3\n"
                 "wfi");
  }
}

void idleForever() {
  for (;;) {
    asm volatile("msr daifclr, #2\n"
                 "wfi");
  }
}

// Nothing to stop. The virt board's secondary cores are held powered off by PSCI until the kernel
// issues CPU_ON, and it does not yet.
void stopOtherProcessors() {}

void writeThreadPointer(void *address) { asm volatile("msr tpidr_el0, %0" ::"r"(address)); }

void dumpTrapFrame(const TrapFrame *frame) {
  DbgPrintf("Instruction pointer: %p", frame->elr);
  DbgPrintf("Exception syndrome: %llx", frame->errorCode);
  DbgPrintf("Fault address: %p", frame->faultAddress);
  DbgPrintf("Processor state: %llx", frame->spsr);

  // Which stack pointer was in use is what the saved mode says. A frame from the kernel was taken
  // on SP_EL1 and its value is not saved anywhere, because it is this frame's own address plus the
  // frame -- SP_EL0 is whatever user mode last left there, and reporting that for a kernel fault
  // says nothing and looks like a null stack pointer.
  if (fromUserMode(frame)) {
    DbgPrintf("Stack pointer: %p (EL0)", frame->sp);
  } else {
    DbgPrintf("Stack pointer: %p", reinterpret_cast<uintptr_t>(frame) + sizeof(*frame));
  }

  DbgPrintf("Link register: %p", frame->x[30]);
}

// The per-processor block is reached through TPIDR_EL1, and there is not one yet: the boot
// processor's is built when the scheduler is, and the register is written then. Until then nothing
// is running that has a thread, and saying so is more useful than pretending otherwise.
Thread *currentThread() { return nullptr; }
} // namespace desktop::kernel

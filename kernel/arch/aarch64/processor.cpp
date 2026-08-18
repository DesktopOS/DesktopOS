/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Processor support
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/context.h>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/process.h>
#include <kernel/processor.h>

namespace desktop::kernel {

void cpuRelax() { asm volatile("yield"); }

// Provisional. The interrupt protection level belongs in ICC_PMR_EL1, which is the GIC's priority
// mask and the direct analogue of x86's CR8 -- but the GICv3 system register interface is not
// usable until ICC_SRE_EL1.SRE has been set, and that happens when the interrupt controller is
// brought up. Until then this is a software level plus the one thing the processor can do on its
// own, which is mask IRQs outright.
//
// Coarse, and knowingly so: every level above kNormal masks everything, so a raise to kDispatch
// keeps out interrupts that should have been let through. Nothing takes interrupts yet, so nothing
// can tell. It also relies on there being one processor, which is true for the same reason.
static Irql CurrentIrql = Irql::kNormal;

Irql getIrql() { return CurrentIrql; }

void setIrql(Irql irql) {
  CurrentIrql = irql;

  if (irql == Irql::kNormal) {
    asm volatile("msr daifclr, #2" ::: "memory");
  } else {
    asm volatile("msr daifset, #2" ::: "memory");
  }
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
  DbgPrintf("Stack pointer: %p", frame->sp);
}

// The per-processor block is reached through TPIDR_EL1, and there is not one yet: the boot
// processor's is built when the scheduler is, and the register is written then. Until then nothing
// is running that has a thread, and saying so is more useful than pretending otherwise.
Thread *currentThread() { return nullptr; }
} // namespace desktop::kernel

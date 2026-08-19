/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Processor initialization
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/boot.h>
#include <arch/exception.h>
#include <arch/gic.h>
#include <kernel/boot.h>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/process.h>
#include <kernel/processor.h>
#include <vector>

namespace desktop::kernel::boot {
namespace {
// The scheduler's interrupt has no handler: what it asks for is a change of stack, which the vector
// path does on its way out. This one only has to exist so that the interrupt is not reported as
// unhandled -- and it never runs, because dispatchInterrupt recognises the number first.
bool dpcIsr(void *) {
  runDeferredProcedureCalls();
  return true;
}
} // namespace

void initializeKernel() {
  Processors = new std::vector<ProcessorControlBlock *>;

  auto block = new ProcessorControlBlock(NumProcessors++);
  Processors->push_back(block);
  StartApData->pcb = block;

  // Which processor this is, in the controller's terms. The x86-64 port keeps the local APIC's
  // identifier here; the equivalent is the affinity in MPIDR_EL1, which is what an interrupt is
  // routed by.
  uint64_t mpidr;
  asm volatile("mrs %0, mpidr_el1" : "=r"(mpidr));
  block->apicId = static_cast<uint8_t>(mpidr & 0xff);

  block->pageDirectory = currentPageDirectory();

  // TPIDR_EL1 is how everything afterwards finds this block, so nothing that calls currentPcb() may
  // run before it. It is unreadable from EL0, which is what makes it safe to keep a kernel pointer
  // in.
  asm volatile("msr tpidr_el1, %0" ::"r"(block));

  // The two software generated interrupts the kernel raises on itself, at the levels they are
  // serviced at: deferred procedure calls at dispatch level, and the scheduler above it.
  installInterruptHandler(kDpcInterrupt, dpcIsr, nullptr);
  enableInterrupt(kDpcInterrupt, Irql::kDispatch);
  // Both at dispatch level, and the scheduler's deliberately not above it. Raising to dispatch has
  // to keep the scheduler out as well as deferred calls, because the scheduler's own lock is a
  // dispatch level lock -- an interrupt that preempts the code holding it and then asks for it
  // again is a deadlock on one processor. The x86-64 port arranges the same thing by giving the two
  // adjacent vectors in one priority class.
  enableInterrupt(kSchedulerInterrupt, Irql::kDispatch);
}

// Nothing to start. The virt board holds its secondary cores powered off until the kernel issues a
// PSCI CPU_ON, and it does not yet -- so this processor is the whole machine.
void initializeProcessors() {}
} // namespace desktop::kernel::boot

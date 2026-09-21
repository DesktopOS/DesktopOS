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
#include <cstdio>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/process.h>
#include <kernel/processor.h>
#include <vector>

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

void completeWrites() { asm volatile("dsb sy" ::: "memory"); }

void idleForever() {
  for (;;) {
    asm volatile("msr daifclr, #2\n"
                 "wfi");
  }
}

// Every other processor, told to stop. There is nothing to acknowledge and nothing to wait for:
// this is the tail of a panic, and what it is for is that no other processor carries on writing to
// the console over the report.
//
// The interrupt routing mode bit means every processor except this one, which is exactly what is
// wanted here and is the one place it is. Its handler halts rather than returning.
void stopOtherProcessors() {
  if (NumProcessors <= 1) {
    return;
  }

  asm volatile("msr s3_0_c12_c11_5, %0\n"
               "isb" ::"r"((1UL << 40) | (static_cast<uint64_t>(kHaltInterrupt) << 24))
               : "memory");
}

void writeThreadPointer(void *address) { asm volatile("msr tpidr_el0, %0" ::"r"(address)); }

bool processorRandom(uint64_t &value) {
  // ID_AA64ISAR0_EL1.RNDR, bits 63:60. Zero on every core without Armv8.5-A, including the
  // Cortex-A72 the virt board runs by default and the Raspberry Pi 4's.
  uint64_t features;
  asm volatile("mrs %0, id_aa64isar0_el1" : "=r"(features));
  if (!(features >> 60)) {
    return false;
  }

  // RNDR clears Z on success and sets it when no value was available this time.
  constexpr uint64_t kZero = 1ull << 30;
  for (unsigned attempt = 0; attempt < 10; ++attempt) {
    uint64_t flags;
    asm volatile("mrs %0, s3_3_c2_c4_0\n"
                 "mrs %1, nzcv"
                 : "=r"(value), "=r"(flags));
    if (!(flags & kZero)) {
      return true;
    }
  }

  return false;
}

void dumpTrapFrame(const TrapFrame *frame) {
  char text[256];
  // Which stack pointer was in use is what the saved mode says. A frame from the kernel was taken
  // on SP_EL1 and its value is not saved anywhere, because it is this frame's own address plus the
  // frame -- SP_EL0 is whatever user mode last left there, and reporting that for a kernel fault
  // says nothing and looks like a null stack pointer.
  if (fromUserMode(frame)) {
    snprintf(text, sizeof(text),
             "Instruction pointer: %p\nException syndrome: %lx\nFault address: %p\n"
             "Processor state: %lx\nStack pointer: %p (EL0)\nLink register: %p\n",
             reinterpret_cast<void *>(frame->elr), frame->errorCode,
             reinterpret_cast<void *>(frame->faultAddress), frame->spsr,
             reinterpret_cast<void *>(frame->sp), reinterpret_cast<void *>(frame->x[30]));
  } else {
    snprintf(text, sizeof(text),
             "Instruction pointer: %p\nException syndrome: %lx\nFault address: %p\n"
             "Processor state: %lx\nStack pointer: %p\nLink register: %p\n",
             reinterpret_cast<void *>(frame->elr), frame->errorCode,
             reinterpret_cast<void *>(frame->faultAddress), frame->spsr,
             static_cast<const void *>(frame + 1), reinterpret_cast<void *>(frame->x[30]));
  }
  panicWrite(text);
}

uint_fast32_t NumProcessors;
std::vector<ProcessorControlBlock *> *Processors;

// TPIDR_EL1 is the kernel's own per-processor register -- the counterpart of the x86-64 GS base,
// and unreadable from EL0, which is what makes it safe to keep a kernel pointer in.
ProcessorControlBlock *currentPcb() {
  ProcessorControlBlock *pcb;
  asm volatile("mrs %0, tpidr_el1" : "=r"(pcb));
  return pcb;
}

// SP_EL0 holds the current Thread while kernel code uses SP_EL1. Reading it takes
// one instruction, so migration cannot mix per-CPU state. currentProcess reads
// through that stable Thread object.
Thread *currentThread() {
  Thread *thread;
  asm volatile("mrs %0, sp_el0" : "=r"(thread));
  return thread;
}

// The block still answers this one until there is a thread to ask. Boot runs on the initial stack
// with SP_EL0 at zero and creates the system process before it creates anything to run it, and
// Process::create records itself here for exactly that stretch.
Process *currentProcess() {
  auto thread = currentThread();
  return thread ? thread->process() : currentPcb()->currentProcess;
}

ProcessorControlBlock *pcb(int number) {
  if (number == -1) {
    return currentPcb();
  }

  return Processors->at(number);
}

uint_fast32_t processorCount() { return NumProcessors; }

void invokeScheduler(int number) { sendInterrupt(pcb(number)->apicId, kSchedulerInterrupt); }

void invokeDpc(int number) { sendInterrupt(pcb(number)->apicId, kDpcInterrupt); }

// Runs `function` on every processor, this one included, and does not return until all of them have
// finished with it. The shape is the x86-64 counterpart's and so is the reasoning: the bit each
// target reads is the *requester's* number, so that a processor asked by two others answers both.
void ipiCall(IpiFunction function, void *context) {
  // Nobody to ask. Calling it here is not an optimisation -- an interrupt sent to every processor
  // except this one reaches nothing, and waiting for an acknowledgement that cannot come is a hang.
  if (NumProcessors <= 1) {
    InterruptProtection::Region ipr(Irql::kIpi);
    (*function)(context);
    return;
  }

  InterruptProtection::Region ipr(Irql::kSync);

  currentPcb()->ipiContext = context;
  currentPcb()->ipiFunction = function;
  currentPcb()->ipiOutstandingProcessors = 0;

  auto requester = uint_fast64_t{1} << currentPcb()->number;

  for (uint_fast32_t i = 0; i < NumProcessors; ++i) {
    ++currentPcb()->ipiOutstandingProcessors;
    pcb(i)->ipiRequesters.fetch_or(requester, std::memory_order_release);
  }

  // Every other processor, and then this one. Two writes rather than one because the routing mode
  // bit excludes the processor doing the writing, and this processor has just put itself on the
  // list above.
  asm volatile("msr s3_0_c12_c11_5, %0\n"
               "isb" ::"r"((1UL << 40) | (static_cast<uint64_t>(kIpiInterrupt) << 24))
               : "memory");

  sendSelfInterrupt(kIpiInterrupt);

  while (currentPcb()->ipiOutstandingProcessors.load(std::memory_order_acquire) != 0) {
    cpuRelax();
  }

  currentPcb()->ipiContext = nullptr;
  currentPcb()->ipiFunction = nullptr;
}

// What the interprocessor interrupt runs. Taken all at once rather than read back each time round:
// the set is only ever added to, so a request arriving during the loop is either in this batch or
// in the next one, and the outer loop is what makes sure there is a next one -- two requesters can
// coalesce into a single interrupt at the controller, so returning on an empty batch is the only
// safe place to stop.
void runInterprocessorCalls() {
  for (;;) {
    auto requesters = currentPcb()->ipiRequesters.exchange(0, std::memory_order_acquire);
    if (!requesters) {
      return;
    }

    // The index of each set bit is the number of a requesting processor.
    for (; requesters; requesters &= requesters - 1) {
      auto i = __builtin_ctzl(requesters);

      (*pcb(i)->ipiFunction)(pcb(i)->ipiContext);
      --pcb(i)->ipiOutstandingProcessors;
    }
  }
}

int idleThread(void *context) {
  // Release the startup lock once this thread is running and the boot stack is no longer needed.
  *reinterpret_cast<bool *>(context) = true;

  idleForever();
}

// Nothing to record. On x86-64 a trap from ring three lands on the stack the task state segment
// names, so the segment has to be repointed at every switch. Here a trap from EL0 lands on SP_EL1,
// and SP_EL1 is the register the kernel is already running on -- returning to EL0 pops the incoming
// thread's trap frame off its own kernel stack, which leaves SP_EL1 at the top of exactly the stack
// the next trap should land on.
void setKernelStack(void *top) {}

// There is no I/O space on this architecture, so nothing is ever granted and there is nothing to
// load. ioPortsGrant answers kNoCall, which is what keeps this from being reached with work to do.
void setIoPortPermissions(Process *process) {}

ProcessorControlBlock::ProcessorControlBlock(unsigned number)
    : self(this), currentProcess(nullptr), currentThread(nullptr), dpcLock(Irql::kHigh),
      ipiContext(nullptr), ipiFunction(nullptr), ipiOutstandingProcessors(0), ipiRequesters(0),
      pageDirectory(0), previousThread(nullptr), quantumStart(0), schedulerDeadline(kNoDeadline),
      sliceExpiredDpc(sliceExpired), idleMicroseconds(0), runningProcessId(desktop::kIdleProcessor),
      pageMagazineCount(0), tss(nullptr), ioPortRanges{}, ioPortRangeCount(0), kernelStack(nullptr),
      userStack(nullptr), number(number), apicId(0) {}
} // namespace desktop::kernel

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Processor support
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/context.h>
#include <arch/exception.h>
#include <arch/gic.h>
#include <base/system/system.h>
#include <cstdio>
#include <kernel/debug.h>
#include <kernel/energy.h>
#include <kernel/idle.h>
#include <kernel/kernel.h>
#include <kernel/layout.h>
#include <kernel/package.h>
#include <kernel/process.h>
#include <kernel/processor.h>
#include <utility>
#include <vector>

namespace desktop::kernel {

void cpuRelax() { asm volatile("yield"); }

// ICC_PMR_EL1, the GIC's priority mask, is the counterpart of x86's CR8: arriving interrupts must
// outrank it to be delivered. The protection level itself is in the control block, and the mask
// follows it only from kDevice up; below that it masks nothing, and the dispatch-level interrupts
// are held in software (kernel/interrupt-levels.md).
//
// The sense is inverted. A GIC priority is more important the lower its number, and the mask blocks
// everything numerically greater than or equal to it, so raising the protection level lowers the
// mask. priorityForIrql in <arch/gic.h> defines the mapping and is used both here and when setting
// interrupt priorities, so the two stay consistent.
//
// Reaching the control block takes two instructions, TPIDR_EL1 and then the load or store, so each
// of these masks IRQs around both: otherwise a thread preempted between them could finish against
// the processor it left. Masking IRQs is a PSTATE change, far cheaper than writing the mask, which
// is a system register of the interrupt controller's.
namespace {
uint64_t maskInterrupts() {
  uint64_t daif;
  asm volatile("mrs %0, daif\n"
               "msr daifset, #2"
               : "=r"(daif)::"memory");
  return daif;
}

void restoreInterrupts(uint64_t daif) { asm volatile("msr daif, %0" ::"r"(daif) : "memory"); }

// The mask for a level: its own priority from kDevice, and kNormal's, which masks nothing, below.
uint64_t maskFor(Irql irql) {
  return priorityForIrql((irql >= Irql::kDevice) ? irql : Irql::kNormal);
}

// Sends this processor's control block's deferred interrupts to itself, with IRQs masked, so they
// arrive once the caller unmasks them. The scheduler's first, as the DPC's would wait behind it
// anyway at the same priority.
void sendDeferredLocked(ProcessorControlBlock &block) {
  auto deferred = std::exchange(block.deferredDispatch, 0);
  if (deferred & kDeferredScheduler) {
    sendInterrupt(block.apicId, kSchedulerInterrupt);
  }
  if (deferred & kDeferredDpc) {
    sendInterrupt(block.apicId, kDpcInterrupt);
  }
}
} // namespace

Irql getIrql() {
  auto daif = maskInterrupts();
  auto irql = currentPcb()->irql;
  restoreInterrupts(daif);
  return static_cast<Irql>(irql);
}

Irql swapIrql(Irql irql) {
  auto daif = maskInterrupts();
  auto &block = *currentPcb();
  auto previous = static_cast<Irql>(block.irql);
  block.irql = static_cast<uint8_t>(irql);

  if ((previous >= Irql::kDevice) || (irql >= Irql::kDevice)) {
    asm volatile("msr s3_0_c4_c6_0, %0" ::"r"(maskFor(irql)) : "memory");

    // Lowering the mask must let a pending interrupt in once IRQs are unmasked, and raising it must
    // keep one out; neither is guaranteed without these barriers.
    asm volatile("dsb sy\n"
                 "isb" ::
                     : "memory");
  }

  if ((irql < Irql::kDispatch) && block.deferredDispatch) {
    sendDeferredLocked(block);
  }

  restoreInterrupts(daif);
  return previous;
}

void deferDispatch(uint8_t bit) {
  auto daif = maskInterrupts();
  currentPcb()->deferredDispatch |= bit;
  restoreInterrupts(daif);
}

void deliverDeferredDispatch() {
  auto daif = maskInterrupts();
  sendDeferredLocked(*currentPcb());
  restoreInterrupts(daif);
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
    timerQueueIdle();

    currentPcb()->idleStateEntries[0].fetch_add(1, std::memory_order_relaxed);
    asm volatile("msr daifclr, #2\n"
                 "wfi");
  }
}

// Nothing describes deeper states on the boards here: PSCI's CPU_SUSPEND would need the
// devicetree's idle-states, which neither has. Every processor waits in WFI.
SystemCallError setIdleStates(unsigned, const IdleState *, size_t) {
  return SystemCallError::kNoCall;
}

// Neither board's devicetree describes operating points, so frequencies stay as firmware set them.
SystemCallError setPerformanceStates(unsigned, uint32_t, const PerformanceState *, size_t,
                                     uint32_t) {
  return SystemCallError::kNoCall;
}

void performanceSwitch(bool, bool, uint64_t) {}

SystemCallError setPerformancePreference(PerformancePreference) { return SystemCallError::kNoCall; }

SystemCallError readPerformanceLevels(SystemPerformanceLevels *, size_t, size_t &) {
  return SystemCallError::kNoCall;
}

uint32_t referenceCycleMegahertz() { return 0; }

// Neither board has a counter of the energy its processors use.
SystemCallError readEnergy(SystemEnergyInfo &, SystemCoreEnergy *, size_t, size_t &) {
  return SystemCallError::kNoCall;
}

void energySwitch(bool, uint64_t) {}

// Nor has either registers for its package's temperature, limits or idle time.
SystemCallError readPackage(SystemPackageInfo &) { return SystemCallError::kNoCall; }

SystemCallError readProcessorTemperatures(SystemProcessorTemperature *, size_t, size_t &) {
  return SystemCallError::kNoCall;
}

// Tells every other processor to stop, at the end of a panic, so none keeps writing to the console
// over the report. Nothing is acknowledged or waited for.
//
// The routing mode bit targets every processor except this one, which is exactly what is needed
// here. The handler halts rather than returning.
bool stopOtherProcessors() {
  if (NumProcessors <= 1) {
    return true;
  }

  asm volatile("msr s3_0_c12_c11_5, %0\n"
               "isb" ::"r"((1UL << 40) | (static_cast<uint64_t>(kHaltInterrupt) << 24))
               : "memory");
  return true;
}

// The halt interrupt cannot interrupt a processor that masked it, so there is nothing to ask.
void requestPanicSnapshots(uint64_t) {}

void writeThreadPointer(void *address) { asm volatile("msr tpidr_el0, %0" ::"r"(address)); }

void processorCapabilities(uint64_t &hwcap, uint64_t &hwcap2) {
  uint64_t isar0, pfr0;
  asm volatile("mrs %0, id_aa64isar0_el1" : "=r"(isar0));
  asm volatile("mrs %0, id_aa64pfr0_el1" : "=r"(pfr0));
  auto field = [](uint64_t value, unsigned shift) { return (value >> shift) & 0xf; };

  // The bits of Linux's arch/arm64/include/uapi/asm/hwcap.h. SVE is left out: the kernel does not
  // give EL0 access to its registers (CPACR_EL1.ZEN), so its instructions would trap.
  hwcap = 0;
  hwcap2 = 0;
  if (field(pfr0, 16) != 0xf) {
    hwcap |= 1u << 0; // FP
  }
  if (field(pfr0, 20) != 0xf) {
    hwcap |= 1u << 1; // ASIMD
  }
  if (field(isar0, 4) >= 1) {
    hwcap |= 1u << 3; // AES
  }
  if (field(isar0, 4) >= 2) {
    hwcap |= 1u << 4; // PMULL
  }
  if (field(isar0, 8) >= 1) {
    hwcap |= 1u << 5; // SHA1
  }
  if (field(isar0, 12) >= 1) {
    hwcap |= 1u << 6; // SHA2
  }
  if (field(isar0, 12) >= 2) {
    hwcap |= 1u << 21; // SHA512
  }
  if (field(isar0, 16) >= 1) {
    hwcap |= 1u << 7; // CRC32
  }
  if (field(isar0, 20) >= 2) {
    hwcap |= 1u << 8; // ATOMICS
  }
  if (field(isar0, 28) >= 1) {
    hwcap |= 1u << 12; // ASIMDRDM
  }
  if (field(isar0, 32) >= 1) {
    hwcap |= 1u << 17; // SHA3
  }
  if (field(isar0, 36) >= 1) {
    hwcap |= 1u << 18; // SM3
  }
  if (field(isar0, 40) >= 1) {
    hwcap |= 1u << 19; // SM4
  }
  if (field(isar0, 44) >= 1) {
    hwcap |= 1u << 20; // ASIMDDP
  }
  if (field(isar0, 60) >= 1) {
    hwcap2 |= 1u << 16; // RNG
  }
}

bool processorRandom(uint64_t &value) {
  // ID_AA64ISAR0_EL1.RNDR, bits 63:60. Zero on cores without Armv8.5-A, including the virt board's
  // default Cortex-A72.
  uint64_t features;
  asm volatile("mrs %0, id_aa64isar0_el1" : "=r"(features));
  if (!(features >> 60)) {
    return false;
  }

  // RNDR clears Z on success and sets it when no value was available.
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
  // The saved mode says which stack pointer was in use. A kernel frame was taken on SP_EL1, whose
  // value is this frame's address plus its size and is not saved; SP_EL0 holds whatever user mode
  // left there, which would be meaningless (and look like a null stack pointer) for a kernel fault.
  if (fromUserMode(frame)) {
    snprintf(text, sizeof(text),
             "Instruction pointer: %p\nException syndrome: %lx\nFault address: %p\n"
             "Processor state: %lx\nStack pointer: %p (EL0)\nLink register: %p\n",
             reinterpret_cast<void *>(frame->elr), frame->errorCode,
             reinterpret_cast<void *>(frame->faultAddress), frame->spsr,
             reinterpret_cast<void *>(frame->sp), reinterpret_cast<void *>(frame->x[30]));
  } else {
    // The instruction pointer and link register as Kernel.dbg names them (kernelLinkAddress).
    snprintf(text, sizeof(text),
             "Instruction pointer: %p\nException syndrome: %lx\nFault address: %p\n"
             "Processor state: %lx\nStack pointer: %p\nLink register: %p\n",
             reinterpret_cast<void *>(kernelLinkAddress(frame->elr)), frame->errorCode,
             reinterpret_cast<void *>(frame->faultAddress), frame->spsr,
             static_cast<const void *>(frame + 1),
             reinterpret_cast<void *>(kernelLinkAddress(frame->x[30])));
  }
  panicWrite(text);
}

uint_fast32_t NumProcessors;
std::vector<ProcessorControlBlock *> *Processors;

// TPIDR_EL1 is the kernel's per-processor register (the counterpart of the x86-64 GS base),
// unreadable from EL0, so it can safely hold a kernel pointer.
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

// Falls back to the control block until there is a thread. Boot runs on the initial stack with
// SP_EL0 at zero and creates the system process before any thread, and Process::create records
// itself here for that period.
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

// A processor at kDispatch or above asking itself holds the request rather than interrupting
// itself, which an interrupt arriving now would only do too (kernel/interrupt-levels.md).
void invokeScheduler(int number) {
  if (((number < 0) || (pcb(number) == currentPcb())) && (getIrql() >= Irql::kDispatch)) {
    deferDispatch(kDeferredScheduler);
    return;
  }
  sendInterrupt(pcb(number)->apicId, kSchedulerInterrupt);
}

void invokeDpc(int number) {
  if (((number < 0) || (pcb(number) == currentPcb())) && (getIrql() >= Irql::kDispatch)) {
    deferDispatch(kDeferredDpc);
    return;
  }
  sendInterrupt(pcb(number)->apicId, kDpcInterrupt);
}

// Runs `function` on every processor, including this one, and returns when all have finished. Works
// like the x86-64 version: each target reads the requester's number, so a processor asked by two
// others answers both.
void ipiCall(IpiFunction function, void *context) {
  // No other processors. Calling the function directly is required, not an optimization: an
  // interrupt to every processor except this one reaches nothing, and waiting for an
  // acknowledgement would hang.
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

  // Every other processor, then this one. Two writes because the routing mode bit excludes the
  // writing processor, which has just added itself to the list above.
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

// Handles the IPI. The requester set is taken all at once rather than rechecked each iteration: it
// only grows, so a request arriving during the loop is in this batch or the next. Two requesters
// can coalesce into one interrupt at the controller, so the outer loop only stops on an empty
// batch.
void runInterprocessorCalls() {
  for (;;) {
    auto requesters = currentPcb()->ipiRequesters.exchange(0, std::memory_order_acquire);
    if (!requesters) {
      return;
    }

    // Each set bit's index is a requesting processor's number.
    for (; requesters; requesters &= requesters - 1) {
      auto i = __builtin_ctzl(requesters);

      (*pcb(i)->ipiFunction)(pcb(i)->ipiContext);
      currentPcb()->ipiCalls.fetch_add(1, std::memory_order_relaxed);
      --pcb(i)->ipiOutstandingProcessors;
    }
  }
}

int idleThread(void *context) {
  // Release the startup lock once this thread is running and the boot stack is no longer needed.
  *reinterpret_cast<bool *>(context) = true;

  idleForever();
}

// Nothing to do. On x86-64 a trap from ring three lands on the stack the TSS names, so the TSS is
// updated at every switch. Here a trap from EL0 lands on SP_EL1, which the kernel is already
// running on: returning to EL0 pops the incoming thread's trap frame off its own kernel stack,
// leaving SP_EL1 at the top of the stack the next trap should use.
void setKernelStack(void *top) {}

// No I/O space on this architecture, so nothing is ever granted. ioPortsGrant returns kNoCall, so
// this is never reached with anything to do.
void setIoPortPermissions(Process *process) {}

// Nothing to do: each run saves a guest's state as it stops.
void unloadGuest(Thread *) {}

ProcessorControlBlock::ProcessorControlBlock(unsigned number)
    : self(this), currentProcess(nullptr), currentThread(nullptr),
      dpcLock("processor dpc queue", Irql::kHigh), ipiContext(nullptr), ipiFunction(nullptr),
      ipiOutstandingProcessors(0), ipiRequesters(0), pageDirectory(0), previousThread(nullptr),
      quantumStart(0), schedulerDeadline(kNoDeadline), timerQueueDue(kNoDeadline),
      timerQueueDpc(processTimers), sliceExpiredDpc(sliceExpired), idleMicroseconds(0),
      idleStates{}, idleStateCount(0), idleHistory(), idleStateEntries{}, idleStateMicroseconds{},
      ipiCalls(0), runningProcessId(desktop::kIdleProcessor), pageMagazineCount(0), tss(nullptr),
      ioPortRanges{}, ioPortRangeCount(0), kernelStack(nullptr), userStack(nullptr), number(number),
      apicId(0) {}
} // namespace desktop::kernel

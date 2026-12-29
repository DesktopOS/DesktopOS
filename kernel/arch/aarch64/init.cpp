/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Processor initialization
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/boot.h>
#include <arch/exception.h>
#include <arch/hyp.h>
#include <arch/interrupt_controller.h>
#include <arch/pte.h>
#include <arch/time.h>
#include <kernel/boot.h>
#include <kernel/commandline.h>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/process.h>
#include <kernel/processor.h>
#include <utility>
#include <vector>

namespace desktop::kernel::boot {
namespace {
// The scheduler interrupt has no real handler: it requests a stack switch, which the vector path
// does on its way out. This only exists so the interrupt is not reported as unhandled, and never
// runs because dispatchInterrupt recognizes the number first.
bool dpcIsr(void *) {
  runDeferredProcedureCalls();
  return true;
}

bool ipiIsr(void *) {
  runInterprocessorCalls();
  return true;
}

// A panic on another processor. Nothing is unwound or reported; this processor just stops, so its
// output does not interleave with the panic report.
bool haltIsr(void *) {
  haltForever();
  return true;
}

// Enable per-CPU interrupts. Scheduler and DPC interrupts share dispatch level so
// neither can preempt code holding a dispatch-level lock. Attach shared handlers once.
void enableProcessorInterrupts() {
  enableInterrupt(kDpcInterrupt, Irql::kDispatch);
  enableInterrupt(kSchedulerInterrupt, Irql::kDispatch);
  enableInterrupt(kIpiInterrupt, Irql::kIpi);
  enableInterrupt(kHaltInterrupt, Irql::kHigh);
}

// Publishes the control block this processor will use. TPIDR_EL1 is unreadable from EL0, so it can
// safely hold a kernel pointer. Nothing that calls currentPcb() may run before this. Until now it
// pointed at the stand-in block (start.S), whose protection level and held interrupts move here,
// with interrupts masked so nothing arrives between the copy and the switch.
void adoptControlBlock(ProcessorControlBlock *block) {
  block->apicId = readAffinity();

  uint64_t daif;
  asm volatile("mrs %0, daif\n"
               "msr daifset, #3"
               : "=r"(daif)::"memory");
  ProcessorControlBlock *previous;
  asm volatile("mrs %0, tpidr_el1" : "=r"(previous));
  block->irql = previous->irql;
  block->deferredDispatch = std::exchange(previous->deferredDispatch, 0);
  block->interruptsHeld = previous->interruptsHeld;
  asm volatile("msr tpidr_el1, %0" ::"r"(block) : "memory");
  asm volatile("msr daif, %0" ::"r"(daif) : "memory");
}

// Privileged Access Never, ARMv8.1's counterpart of SMAP; see PrivilegedAccessNever. Fetching is
// already refused, since every page EL0 can reach is mapped privileged execute-never (arch/pte.h).
// The kernel reaches user memory through the direct map (kernel/memory/memory.md#user-memory). Its
// one use of a user address is cacheWriteback and cacheInvalidate, whose DC instructions PAN does
// not restrict.
//
// Every processor is assumed to implement it if the boot processor does, since the flag is one for
// the machine. The register is named by its encoding, since the assembler accepts PAN's name only
// for ARMv8.1 and the kernel is built for ARMv8.0.
void enablePrivilegedAccessNever() {
  constexpr uint64_t kSctlrSpan = uint64_t{1} << 23;
  uint64_t memoryFeatures;
  asm volatile("mrs %0, id_aa64mmfr1_el1" : "=r"(memoryFeatures));
  auto implemented = ((memoryFeatures >> 20) & 0xf) != 0;

  if (implemented) {
    uint64_t control;
    asm volatile("mrs %0, sctlr_el1" : "=r"(control));
    asm volatile("msr sctlr_el1, %0\n"
                 "isb" ::"r"(control & ~kSctlrSpan)
                 : "memory");
    asm volatile("msr S3_0_C4_C2_3, %0\n"
                 "isb" ::"r"(kSpsrPan)
                 : "memory");
  }

  if (currentPcb()->number == 0) {
    PrivilegedAccessNever = implemented;
    DbgPrintf("Privileged access never %s", implemented ? "on" : "unavailable");
  }
}

// Has the processor set the access flag of an entry it uses; see recordsAccesses. As with
// Privileged Access Never, every processor is assumed to be able to if the boot processor is.
void enableAccessRecords() {
  constexpr uint64_t kTcrHardwareAccessFlag = uint64_t{1} << 39;
  uint64_t memoryFeatures;
  asm volatile("mrs %0, id_aa64mmfr1_el1" : "=r"(memoryFeatures));
  auto implemented = (memoryFeatures & 0xf) != 0;

  if (implemented) {
    uint64_t control;
    asm volatile("mrs %0, tcr_el1" : "=r"(control));
    asm volatile("msr tcr_el1, %0\n"
                 "isb" ::"r"(control | kTcrHardwareAccessFlag)
                 : "memory");

    // The TLB may hold the setting with each translation.
    invalidateLocalTlb();
  }

  if (currentPcb()->number == 0) {
    AccessesRecorded = implemented;
    DbgPrintf("Page access records %s", implemented ? "on" : "unavailable");
  }
}

// PSCI's configuration, from setPsci. The conduit is used by every psciCall; the function ID only
// by startProcessors, since CPU_ON is the one function whose number the tree provides.
bool PsciPresent = false;
uint32_t PsciCpuOn = 0;
bool PsciHypervisorCall = false;

// The stack a secondary boots on until the scheduler switches it to its idle thread's. Four pages,
// the kernel stack size, allocated from the pool because it is never freed.
constexpr size_t kBootStackPages = 4;

// Writes a range back to memory, for a processor that reads it with its caches off.
void cleanToMemory(const void *start, size_t size) {
  uint64_t type;
  asm volatile("mrs %0, ctr_el0" : "=r"(type));
  auto line = size_t{4} << ((type >> 16) & 0xf);

  auto end = reinterpret_cast<uintptr_t>(start) + size;
  for (auto at = reinterpret_cast<uintptr_t>(start) & ~(line - 1); at < end; at += line) {
    asm volatile("dc cvac, %0" ::"r"(at) : "memory");
  }
  asm volatile("dsb sy" ::: "memory");
}

// Starts a processor at `entry`, a physical address. False if it refused.
bool startProcessor(const ProcessorDescription &processor, physaddr_t entry) {
  if (!processor.releaseAddress) {
    auto result = psciCall(PsciCpuOn, processor.affinity, entry, 0);
    if (result < 0) {
      DbgPrintf("Processor with affinity %lx refused to start (%ld)", processor.affinity, result);
    }
    return result >= 0;
  }

  // It is waiting in WFE for the address to stop being zero, reading memory directly. The address
  // is in RAM, which the direct map covers, or in memory of the firmware's own that it does not,
  // and mapIoSpace maps either.
  auto release = static_cast<volatile uint64_t *>(
      mapIoSpace(processor.releaseAddress, sizeof(uint64_t), MemoryPermissions::kReadWrite));
  *release = entry;
  cleanToMemory(const_cast<const uint64_t *>(release), sizeof(uint64_t));
  asm volatile("sev");
  unmapIoSpace(const_cast<uint64_t *>(release));
  return true;
}
} // namespace

void setPsci(bool hypervisorCall, uint32_t cpuOn) {
  PsciPresent = true;
  PsciHypervisorCall = hypervisorCall;
  PsciCpuOn = cpuOn;
}

bool hasPsci() { return PsciPresent; }

int64_t psciCall(uint32_t function, uint64_t first, uint64_t second, uint64_t third) {
  register uint64_t x0 asm("x0") = function;
  register uint64_t x1 asm("x1") = first;
  register uint64_t x2 asm("x2") = second;
  register uint64_t x3 asm("x3") = third;

  // The instruction cannot be a parameter, so the branch is here rather than inside one asm. Both
  // trap to whatever implements PSCI (a hypervisor above this kernel, or the secure world); the
  // devicetree says which.
  if (PsciHypervisorCall) { // NOLINT(bugprone-branch-clone): the trap instruction is the branch.
    asm volatile("hvc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x3) : "memory");
  } else {
    asm volatile("smc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x3) : "memory");
  }

  return static_cast<int64_t>(x0);
}

void initializeKernel() {
  Processors = new std::vector<ProcessorControlBlock *>;

  auto block = new ProcessorControlBlock(NumProcessors);
  Processors->push_back(block);
  ++NumProcessors;
  StartApData->pcb = block;
  block->pageDirectory = currentPageDirectory();

  adoptControlBlock(block);
  initializeAddressSpaceTags();
  initializeHypervisor();
  initializeGuestProcessor();

  // Before any thread is prepared, since a kernel thread's first SPSR carries the flag.
  enablePrivilegedAccessNever();
  enableAccessRecords();

  installInterruptHandler(kDpcInterrupt, dpcIsr, nullptr);
  installInterruptHandler(kIpiInterrupt, ipiIsr, nullptr);
  installInterruptHandler(kHaltInterrupt, haltIsr, nullptr);
  enableProcessorInterrupts();

  // Pages may be cached in control blocks from now on. Not before: currentPcb() reads a register
  // this function sets, and archPrepareKernelAddressSpace allocates well before this.
  PageMagazinesEnabled = true;

#ifdef DBG
  lockOrderStart();
  lockOrderSelfTest();
#endif
}

// Where a processor the kernel started arrives from start.S, on its own stack with the MMU on and
// nothing else set up. Does not return: the scheduler runs the idle thread on its own stack,
// abandoning this one.
void applicationProcessorStartup() {
  // First, since every lock and initializeExceptionHandling's protection level use the block.
  adoptControlBlock(StartApData->pcb);
  initializeExceptionHandling();
  enablePrivilegedAccessNever();
  enableAccessRecords();

  // Switch to the starting processor's address space, which also drops the identity map this
  // processor arrived on.
  switchPageTables(currentPcb()->pageDirectory);
  invalidateLocalTlb();
  initializeHypervisor();

  // This processor's part of the interrupt controller and timer. What the processors share, such as
  // the handler lists, is already set up.
  initializeProcessorInterrupts();
  enableProcessorInterrupts();
  initializeProcessorTimer();
  initializeGuestProcessor();

  DbgPrintf("Processor %u (affinity %lx) initialized", currentPcb()->number, currentPcb()->apicId);

  // The idle thread releases the boot stack: it sets initFinished once running, after which this
  // stack is unused.
  currentPcb()->idleThread =
      Thread::create(idleThread, const_cast<bool *>(&StartApData->initFinished));

  currentPcb()->idleThread->setPriority(Thread::Priority::kIdle);

  scheduleFromBoot("An application processor was never scheduled");
}

void startProcessors(const ProcessorDescription *processors, size_t count) {
  auto entry = virtualAddressToPhysical(&secondaryEntry);

  // As on the PC: the number of processors to start, for telling faults that need more than one
  // processor from faults that do not.
  auto processorLimit = commandLineNumber("smp", 0);

  for (size_t i = 0; i < count; ++i) {
    // The boot processor is already running and has a control block. Matched by affinity, since the
    // tree may list processors in any order.
    auto &processor = processors[i];
    if (processor.affinity == currentPcb()->apicId) {
      continue;
    }

    if (!processor.releaseAddress && !hasPsci()) {
      DbgPrintf("Processor with affinity %lx is not started: the devicetree does not say how",
                processor.affinity);
      continue;
    }

    if (processorLimit && (NumProcessors >= processorLimit)) {
      DbgPrintf("Processor with affinity %lx is not started: smp=%llu", processor.affinity,
                static_cast<unsigned long long>(processorLimit));
      continue;
    }

    // One at a time: there is a single startup structure, and a second processor started before the
    // first had read it would read the wrong stack.
    //
    // The new processor starts in this processor's address space and process, since the scheduler,
    // the last thing it reaches, is what moves it out of them.
    auto block = new ProcessorControlBlock(NumProcessors);
    block->apicId = processor.affinity;
    block->currentProcess = currentPcb()->currentProcess;
    block->pageDirectory = currentPcb()->pageDirectory;

    auto stack = allocatePool(kBootStackPages * kPageSize, MemoryPermissions::kReadWrite,
                              KernelUse::kStacks);

    StartApData->pcb = block;
    StartApData->stack = reinterpret_cast<uintptr_t>(stack) + kBootStackPages * kPageSize;
    StartApData->kernelRoot = kernelPageDirectory();
    StartApData->virtualOffset =
        reinterpret_cast<uintptr_t>(&__executable_start) - Layout.imagePhysical;
    StartApData->initFinished = false;

    // Written back before the processor that reads it starts. It comes up with caches and MMU off,
    // so it reads memory directly, not this processor's cache.
    cleanToMemory(StartApData, sizeof(*StartApData));

    if (!startProcessor(processor, entry)) {
      delete block;
      continue;
    }

    Processors->push_back(block);
    ++NumProcessors;

    while (!StartApData->initFinished) {
      cpuRelax();
    }
  }
}
} // namespace desktop::kernel::boot

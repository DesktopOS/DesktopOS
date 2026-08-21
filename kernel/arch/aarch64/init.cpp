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
#include <arch/pte.h>
#include <arch/time.h>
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

bool ipiIsr(void *) {
  runInterprocessorCalls();
  return true;
}

// A panic on another processor. Nothing is unwound and nothing is reported: what this is for is to
// stop, so that the report being written elsewhere is not interleaved with anything.
bool haltIsr(void *) {
  haltForever();
  return true;
}

// The interrupts every processor raises on itself or is raised on by another, at the levels they
// are serviced at.
//
// Deferred calls and the scheduler are both at dispatch level, and the scheduler's is deliberately
// not above it: raising to dispatch has to keep the scheduler out as well as deferred calls,
// because the scheduler's own lock is a dispatch level lock -- an interrupt that preempts the code
// holding it and then asks for it again is a deadlock on one processor. The x86-64 port arranges
// the same thing by giving the two adjacent vectors in one priority class.
//
// The enables are per processor, because a software generated interrupt lives in the redistributor
// and every processor has one of those. The handlers are not: the list is shared, so they are
// attached once.
void enableProcessorInterrupts() {
  enableInterrupt(kDpcInterrupt, Irql::kDispatch);
  enableInterrupt(kSchedulerInterrupt, Irql::kDispatch);
  enableInterrupt(kIpiInterrupt, Irql::kIpi);
  enableInterrupt(kHaltInterrupt, Irql::kHigh);
}

// The block this processor is about to run on, published where everything afterwards will look for
// it. TPIDR_EL1 is unreadable from EL0, which is what makes it safe to keep a kernel pointer in,
// and nothing that calls currentPcb() may run before this.
void adoptControlBlock(ProcessorControlBlock *block) {
  block->apicId = readAffinity();
  asm volatile("msr tpidr_el1, %0" ::"r"(block));
}

// PSCI, as the devicetree described it. Filled in before the first processor is started and read by
// nothing else.
uint32_t PsciCpuOn = 0xc4000003;
bool PsciHypervisorCall = true;

int64_t psciCall(uint32_t function, uint64_t first, uint64_t second, uint64_t third) {
  register uint64_t x0 asm("x0") = function;
  register uint64_t x1 asm("x1") = first;
  register uint64_t x2 asm("x2") = second;
  register uint64_t x3 asm("x3") = third;

  // Which instruction it is cannot be a parameter, so the branch is here rather than inside one
  // asm. Both are a trap to whatever implements the interface -- the hypervisor level above this
  // kernel, or the secure world -- and the devicetree is what says which one that is.
  if (PsciHypervisorCall) { // NOLINT(bugprone-branch-clone): the trap instruction is the branch.
    asm volatile("hvc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x3) : "memory");
  } else {
    asm volatile("smc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x3) : "memory");
  }

  return static_cast<int64_t>(x0);
}

// The stack a secondary boots on, until the scheduler gives it its idle thread's. Four pages, which
// is what a kernel stack is, and out of the pool because it has to be there for good.
constexpr size_t kBootStackPages = 4;
} // namespace

void initializeKernel() {
  Processors = new std::vector<ProcessorControlBlock *>;

  auto block = new ProcessorControlBlock(NumProcessors);
  Processors->push_back(block);
  ++NumProcessors;
  StartApData->pcb = block;
  block->pageDirectory = currentPageDirectory();

  adoptControlBlock(block);

  installInterruptHandler(kDpcInterrupt, dpcIsr, nullptr);
  installInterruptHandler(kIpiInterrupt, ipiIsr, nullptr);
  installInterruptHandler(kHaltInterrupt, haltIsr, nullptr);
  enableProcessorInterrupts();

  // Pages may be kept in control blocks from here on. Not before: currentPcb() reads a register
  // this function programs, and archPrepareKernelAddressSpace allocates well before it runs.
  PageMagazinesEnabled = true;
}

// Where a processor the kernel started arrives, from start.S, on a stack of its own with the MMU on
// and nothing else set up. It does not return: the scheduler takes this processor and runs its idle
// thread on the idle thread's own stack, abandoning the one this is standing on.
void applicationProcessorStartup() {
  initializeExceptionHandling();
  adoptControlBlock(StartApData->pcb);

  // The address space the processor that started this one is in, which is also what retires the
  // identity map this arrived on: TTBR0 held the boot tables that carried the instruction stream
  // across enabling translation, and everything since has been in the high half.
  switchPageTables(currentPcb()->pageDirectory);
  invalidateLocalTlb();

  // This processor's half of the controller and of the timer. The distributor and the handler lists
  // are already up; what is left is a redistributor, a CPU interface and a comparator, all of which
  // belong to one processor and none of which anybody else could have programmed.
  initializeProcessorInterrupts();
  enableProcessorInterrupts();
  initializeProcessorTimer();

  DbgPrintf("Processor %u (affinity %llx) initialized", currentPcb()->number, currentPcb()->apicId);

  // Its idle thread, which is what releases the boot stack: the thread sets initFinished once it is
  // running, which is the point at which this stack is no longer anybody's.
  currentPcb()->idleThread =
      Thread::create(idleThread, const_cast<bool *>(&StartApData->initFinished));

  currentPcb()->idleThread->setPriority(Thread::Priority::kIdle);

  invokeScheduler(-1);
  panic("An application processor was never scheduled");
}

void startProcessors(const uint64_t *affinities, size_t count, bool hypervisorCall,
                     uint32_t cpuOn) {
  PsciHypervisorCall = hypervisorCall;
  PsciCpuOn = cpuOn;

  auto entry = reinterpret_cast<uintptr_t>(&secondaryEntry) - kKernelMappingBase;

  for (size_t i = 0; i < count; ++i) {
    // The one this kernel booted on, which is already running and has a control block. Compared by
    // affinity rather than by position, because the tree's order is the tree's.
    if (affinities[i] == currentPcb()->apicId) {
      continue;
    }

    // One at a time, and the wait at the bottom is what makes that safe: there is one startup
    // structure, and a second processor started before the first had read it would read the wrong
    // stack out of it.
    // Everything it cannot work out for itself. A processor comes up in the address space and the
    // process this one is in, because the scheduler is what moves it out of them and the scheduler
    // is the last thing it reaches.
    auto block = new ProcessorControlBlock(NumProcessors);
    block->apicId = affinities[i];
    block->currentProcess = currentPcb()->currentProcess;
    block->pageDirectory = currentPcb()->pageDirectory;

    auto stack = allocatePool(kBootStackPages * kPageSize, MemoryPermissions::kReadWrite);

    StartApData->pcb = block;
    StartApData->stack = reinterpret_cast<uintptr_t>(stack) + kBootStackPages * kPageSize;
    StartApData->kernelRoot = kernelPageDirectory();
    StartApData->initFinished = false;

    // Published before the processor that reads it exists. It comes up with its caches off and its
    // MMU off, so what it reads is memory rather than anything this processor's cache is holding.
    asm volatile("dsb sy" ::: "memory");

    auto result = psciCall(PsciCpuOn, affinities[i], entry, 0);
    if (result < 0) {
      DbgPrintf("Processor with affinity %llx refused to start (%lld)", affinities[i], result);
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

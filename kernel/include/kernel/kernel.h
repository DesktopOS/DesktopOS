/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Core kernel support
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <arch/tlb.h>
#include <boost/core/noncopyable.hpp>
#include <boost/intrusive/slist.hpp>
#include <cstdint>
#include <desktop/types.h>
#include <kernel/heap.h>
#include <kernel/idlechoice.h>
#include <kernel/lockup.h>
#include <kernel/memory.h>
#include <kernel/performance.h>
#include <kernel/placement.h>
#include <kernel/process.h>
#include <kernel/spinlock.h>
#include <kernel/timer.h>
#include <vector>

namespace desktop::kernel {
typedef void (*IpiFunction)(void *);

class Dpc : public boost::intrusive::slist_base_hook<>, private boost::noncopyable {
public:
  typedef void (*DpcFunction)(void *context);
  Dpc(DpcFunction function, void *context = nullptr) noexcept;
  bool queue(int number = -1);

private:
  static void handler(TrapFrame *frame);
  friend void runDeferredProcedureCalls();

  void *context_;
  DpcFunction function_;
  Spinlock lock_;
};

// Runs this processor's deferred procedure calls. The port raises an interrupt to get here (a
// vector on x86-64, a software-generated interrupt on aarch64), so it is a free function that
// reaches Dpc::handler as a friend, keeping the queue private.
void runDeferredProcedureCalls();

class InterruptProtection {
public:
  class Region : private boost::noncopyable {
  public:
    explicit Region(Irql irql);
    ~Region();
    void lower();

  private:
    Irql previous_;
  };

  static void lower(Irql irql);
  static Irql raise(Irql irql);
};

struct ProcessorControlBlock {
  // Single pages this processor has taken from the buddy allocator but not handed out.
  //
  // Avoids the allocator lock: allocating a page at a time through it bounces one cache line
  // between processors on every fault, and batching amortizes that. Only unbounded single pages are
  // cached, since a cached page no longer records which region it came from.
  //
  // Capacity is more than twice the batch size, so alternating allocations and frees at the
  // boundary do not refill and drain on every call.
  static constexpr unsigned kPageMagazineCapacity = 64;
  static constexpr unsigned kPageMagazineBatch = 16;

  ProcessorControlBlock(unsigned number);

  ProcessorControlBlock *self;
  Process *currentProcess;
  Thread *currentThread;

  // The interrupt protection level this processor runs at, and the dispatch-level interrupts
  // (kDeferredDpc, kDeferredScheduler) that arrived or were asked for while it was at kDispatch or
  // above, which run once it drops below. Near the front, where the assembly that reads them on
  // aarch64 can reach them. See kernel/interrupt-levels.md.
  uint8_t irql = 0;
  uint8_t deferredDispatch = 0;

  // On aarch64, what the interrupt controller's driver is keeping out of this processor since an
  // interrupt arrived at a level of kDevice or above; zero for nothing. The driver's own encoding.
  uint8_t interruptsHeld = 0;

  // The software interrupts raised on this processor and not yet taken, a bit for each, on an
  // aarch64 machine whose processors have one interrupt to raise on each other. Beside it, how many
  // times in a row a FIQ arrived with nothing to show for it. See kernel/arch/aarch64/aic.cpp.
  std::atomic_uint32_t softwareInterrupts{0};
  unsigned unexplainedInterrupts = 0;

  Spinlock dpcLock;
  boost::intrusive::slist<Dpc> dpcQueue;
  ThreadRef idleThread;
  void *ipiContext;
  IpiFunction ipiFunction;
  std::atomic_int ipiOutstandingProcessors;
  std::atomic_uint_fast64_t ipiRequesters;

  // The root of the address space this processor has loaded, or is about to: switchAddressSpace
  // names it here before loading it, and other processors read it to find who is running an address
  // space.
  physaddr_t pageDirectory;

  // The root of the tables of the guest this processor is running, or is about to, and zero while
  // it is running none. Read by other processors as pageDirectory is. Always zero on aarch64.
  std::atomic<physaddr_t> guestTables{0};

  // The tags this processor's cached translations are under. See
  // kernel/memory/memory.md#address-space-tags.
  ProcessorTags tags;

  // The thread this processor just switched away from, published by Thread::completeSwitch once the
  // incoming stack pointer is loaded. Only accessed by this processor, and null except between
  // those two points.
  Thread *previousThread;

  // When the running thread was switched in. Its time on the processor is now minus this: one
  // atomic store per switch and one read per query.
  //
  // A running total updated from outside could not be kept consistent with the reset at each
  // switch, which takes two writes; anything accumulated between them would be charged to the wrong
  // thread.
  std::atomic_uint_fast64_t quantumStart;

  // Whether the scheduler has interrupted this processor for a waiting thread and it has not chosen
  // one yet. Under the scheduler lock. See Thread::schedule.
  bool switchAsked = false;

  // When this processor next needs a scheduling interrupt: the end of the running thread's slice,
  // or a time the scheduler asked for. kNoDeadline if none.
  //
  // Per processor because the timer comparator is per processor and only its owner can program it.
  // The machine's timer queue (timerQueueDue) is the other use of the local timer.
  std::atomic_uint_fast64_t schedulerDeadline;

  // When this processor has promised to look at the machine's timer queue, or kNoDeadline: the
  // latest the queue's earliest timer may fire, unless another processor promised an earlier look.
  // Its comparator is armed for it. Only this processor writes it, at timer level; the others read
  // it to tell whether the queue is covered. See kernel/time.md#the-timer-queue.
  std::atomic_uint_fast64_t timerQueueDue;

  // When this processor looks at whether a starving thread is due a slice, or zero. Written by its
  // scheduler, and cleared by its timer interrupt (rescueTimer) once the time comes. See
  // kernel/scheduling.md#starving-threads.
  std::atomic_uint_fast64_t rescueAt{0};

  // This processor's look at the timer queue, deferred from its timer interrupt. One per processor
  // for the reason sliceExpiredDpc is.
  Dpc timerQueueDpc;

  // This processor's slice expiry DPC, deferred from its timer interrupt.
  //
  // One per processor: a DPC object can only be queued on one processor at a time, so a shared one
  // would reject a second processor's request while the first holds it. Every processor arms its
  // own comparator, so collisions would be constant, and a processor whose request was rejected
  // would keep its thread until something else triggered the scheduler.
  Dpc sliceExpiredDpc;

  // Microseconds this processor has spent idle. Charged in selectThread with every other thread,
  // but kept here rather than on the system process, or an idle machine would look like the kernel
  // was busy.
  std::atomic_uint_fast64_t idleMicroseconds;

  // The states this processor may idle in, shallowest first, and how many; zero means halting. Only
  // this processor writes them, in an IPI, and only its idle loop reads them with interrupts off,
  // so a reader never sees a table half replaced. See kernel/idle.md.
  IdleState idleStates[kMaxIdleStates];
  unsigned idleStateCount;

  // How long this processor's recent idle periods lasted, for choosing the next one's state.
  idle::History idleHistory;

  // What systemProcessorInfo reports per state; see SystemProcessorInfo.
  std::atomic_uint_fast64_t idleStateEntries[kMaxIdleStates];
  std::atomic_uint_fast64_t idleStateMicroseconds[kMaxIdleStates];

  // Calls another processor asked this one to run through ipiCall, such as TLB invalidations. Each
  // interrupts whatever this processor was doing, and wakes it if idle.
  std::atomic_uint_fast64_t ipiCalls;

  // The frequency governor. See kernel/performance.md.
  ProcessorPerformance performance;

  // The lockup watchdog's checks. See kernel/watchdog.md.
  ProcessorLockup lockup;

  // This processor's kind and capacity, and its part in placing threads on a hybrid machine. See
  // kernel/scheduling.md#placement.
  ProcessorPlacement placement;

  // ID of the process this processor is running, or kIdleProcessor when idle.
  //
  // An ID rather than a pointer, because readers look at other processors' control blocks, where
  // the process can be destroyed mid-read. It lets a reader account for the quantum a thread is in
  // the middle of, which would otherwise be invisible for a thread that is never preempted.
  std::atomic_uint_fast64_t runningProcessId;

  // A lock rather than exclusive access, so a processor that runs out of memory can drain every
  // other processor's magazine before reporting failure. Uncontended on the fast path.
  Spinlock pageMagazineLock{"page magazine"};
  physaddr_t pageMagazine[kPageMagazineCapacity];
  unsigned pageMagazineCount;

  Spinlock heapMagazineLock{"heap magazine"};
  HeapMagazine heapMagazines[kHeapClassCount]{};

  void *tss;

  // The I/O port ranges currently opened in this processor's TSS bitmap. A copy rather than a
  // pointer to the process, since closing them happens on the way out of that process, which may be
  // being destroyed.
  IoPortRange ioPortRanges[kMaxIoPortRanges];
  unsigned ioPortRangeCount;

  // Whether the task register's limit stops short of the TSS's I/O permission bitmap, as an exit
  // from an Intel guest leaves it, until reloadTaskRegister. Only a process holding ports notices.
  bool taskLimitCut = false;

  // The kernel stack a ring three system call lands on, and where it saves the user stack pointer
  // while building its frame. The syscall instruction does not switch stacks, so the entry stub
  // does it using these. Unused on aarch64, where the exception vectors get sp_el1 from the
  // processor.
  void *kernelStack;
  void *userStack;

  unsigned number;

  // How the interrupt controller identifies this processor, for IPIs: the local APIC ID on x86-64
  // and the MPIDR_EL1 affinity on aarch64. 64 bits wide because the ARM value has four affinity
  // levels.
  uint64_t apicId;

  // When this processor next records a profiling sample, or zero while it is not sampling: idle, or
  // the category off. While it is idle, `sampleLeft` keeps how much busy time the next sample was
  // still owed when it went idle, or zero for a whole period. Only this processor uses them, and it
  // changes them only at timer level or above. See kernel/kernel/sampling.cpp.
  uint64_t sampleDue = 0;
  uint64_t sampleLeft = 0;

  // What the interrupt being dispatched interrupted, for the timer's sampling. Set by aarch64's
  // dispatchInterrupt; x86-64's timer vector passes its frame to the handler instead.
  TrapFrame *interruptedFrame = nullptr;

  // The interrupt handler or deferred call this processor is running, or null in a thread's own
  // context, so a wake it makes is credited to it rather than to the thread it interrupted (see
  // Thread::noteWake). Set around each call and restored after, since a handler can interrupt a
  // deferred call.
  const void *servicing = nullptr;

#ifdef DBG
  // The locks this processor holds, for the order checker. See kernel/lock-order.md.
  HeldLocks heldLocks{};
#endif
};

ProcessorControlBlock *currentPcb();

// Asks the scheduler to re-examine what every processor is running. Called from the timer interrupt
// so quanta actually expire; otherwise threads would only be preempted when another becomes ready,
// and equal-priority threads would never take turns.
//
// Deferred through a DPC because the timer interrupt runs above dispatch level, and taking the
// scheduler's dispatch-level lock there would lower the level, which panics.
void reschedule();

// Number of threads on run queues. Used by the idle machine's self-report: a thread that claims to
// be ready while this is zero has been lost by the scheduler, a different bug from one queued but
// never chosen.
size_t queuedThreadCount();

// The calling thread and its process. Each is read from the control block in a single instruction,
// so the result is the caller's own.
//
// currentPcb()->currentThread takes two steps (fetch the block, then read the field), and a thread
// preempted in between resumes on another processor and reads the old processor's block, getting
// whatever runs there now. System call handlers run at passive level where they can be preempted,
// so this matters.
Process *currentProcess();
Thread *currentThread();

int idleThread(void *context);
void ipiCall(IpiFunction function, void *context = nullptr);
void invokeScheduler(int number);

// Starts the scheduler on this processor at the end of its boot, which never returns here, and
// panics with `failure` if it does not start within a second. The request is an interrupt the
// processor sends itself, which need not have arrived when the instruction sending it has retired:
// an x2APIC's command register is a model-specific register, whose write does not wait for
// delivery. Interrupts must be enabled.
[[noreturn]] void scheduleFromBoot(const char *failure);
void kernelThreadStart();
ProcessorControlBlock *pcb(int number);

// Where a processor's control block register (gs, TPIDR_EL1) points from its entry until it
// publishes its own block, so that the protection level, which every lock reads and writes there,
// has a home from the first lock: the boot processor allocates its block, taking the heap's lock to
// do so. Its level and deferred interrupts move to the processor's own block when that is
// published. See kernel/interrupt-levels.md.
extern uint8_t EarlyControlBlock[];

// No deadline, later than any reachable time.
constexpr uint64_t kNoDeadline = UINT64_MAX;

// The earliest time this processor's comparator must fire: its scheduler deadline or its promise to
// look at the timer queue, or kNoDeadline. What the idle loop measures a coming idle period
// against. At timer level, so neither changes while it is read.
uint64_t nextLocalDeadline();

// Programs this processor's comparator for nextLocalDeadline(), or stops it if there is none.
// Callable at any level up to timer level, which it raises to; also used after waking from suspend
// reset the comparator.
void rearmLocalTimer();

// Requests a scheduling interrupt on this processor no later than the given absolute time, such as
// the end of a thread's slice. A processor programs its own comparator, so this writes the register
// directly.
//
// Only moves the deadline earlier: a later deadline is already covered, and moving it would drop
// the earlier request. Callable up to IPI level.
void requestPreemption(uint64_t microseconds);

// Takes back a requestPreemption deadline that is no longer wanted, if it is still the one armed,
// so the processor can sleep past it. A later or earlier deadline someone else asked for stays.
void withdrawPreemption(uint64_t microseconds);

// Called by the timer interrupt, at timer level. Returns when this processor next looks for a
// starving thread to run, or kNoDeadline once that has come, since the interrupt asks for the
// scheduler, which makes the look.
uint64_t rescueTimer(uint64_t now);

// Slice expiry, which asks the scheduler to look again. Declared here because each processor's
// control block holds the DPC that calls it.
void sliceExpired(void *context);

// Sets where a trap from user mode lands. The processor reads it from the TSS on the privilege
// change, so it must point at the incoming thread's kernel stack before that thread runs.
void setKernelStack(void *top);

// Opens the I/O ports `process` holds on this processor and closes those of the previous process.
// Called on every switch, since permission belongs to the process. A null process (a kernel thread)
// closes them all.
//
// No-op on aarch64, which has no I/O space.
void setIoPortPermissions(Process *process);

// Lets go of the guest state the processor holds for the thread switched away from, which is null
// for a processor's first, so another processor can take it, and has the guest told that its
// processor stopped (Vcpu::switchedAway). Called on every switch, with that thread's address space
// still loaded.
//
// No-op on aarch64.
void unloadGuest(Thread *outgoing);

// Ends the running thread. Used by fault handlers to unwind a thread that cannot continue, and by
// the trap return when a thread has been asked to terminate.
//
// Does not return: the thread is handed to the reaper, asks to be descheduled, and halts until the
// scheduler switches away. Its remains are freed from another stack.
[[noreturn]] void terminateCurrentThread();

// The processors this kernel runs on, filled in as each starts. A processor's own block is reached
// through currentPcb().
extern uint_fast32_t NumProcessors;
extern std::vector<ProcessorControlBlock *> *Processors;

// Whether the page allocator may cache pages in control blocks. False until the boot processor has
// one: currentPcb() reads a register initializeKernel programs, and archPrepareKernelAddressSpace
// allocates before that.
extern bool PageMagazinesEnabled;
} // namespace desktop::kernel

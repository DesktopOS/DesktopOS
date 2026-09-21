/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Core kernel support
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <boost/core/noncopyable.hpp>
#include <boost/intrusive/slist.hpp>
#include <cstdint>
#include <desktop/types.h>
#include <kernel/heap.h>
#include <kernel/memory.h>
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

// Runs everything this processor has deferred. The port raises an interrupt to get here -- a vector
// on x86-64, a software generated interrupt on aarch64 -- so the caller is a port rather than the
// class, and reaching Dpc::handler through a friend keeps the queue itself private to it.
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
  // Single pages this processor has taken from the buddy allocator and not handed out yet.
  //
  // The lock is what the magazine exists to avoid: a page at a time through the allocator is one
  // cache line bouncing between four processors on every fault, and a batch amortises it away.
  // Nothing larger than a page and nothing with an address bound on it is ever cached, because a
  // page in here has forgotten which region it came from and a bounded request has to know.
  //
  // The capacity is deliberately more than twice the batch, so that a caller alternating an
  // allocation with a free at the boundary does not refill and drain on every other call.
  static constexpr unsigned kPageMagazineCapacity = 64;
  static constexpr unsigned kPageMagazineBatch = 16;

  ProcessorControlBlock(unsigned number);

  ProcessorControlBlock *self;
  Process *currentProcess;
  Thread *currentThread;
  Spinlock dpcLock;
  boost::intrusive::slist<Dpc> dpcQueue;
  ThreadRef idleThread;
  void *ipiContext;
  IpiFunction ipiFunction;
  std::atomic_int ipiOutstandingProcessors;
  std::atomic_uint_fast64_t ipiRequesters;
  physaddr_t pageDirectory;

  // The thread this processor has just switched off, which Thread::completeSwitch publishes once
  // the incoming stack pointer is loaded. Only this processor touches it, and it is null except
  // between those two points.
  Thread *previousThread;

  // When the thread this processor is running was switched in. How long it has had the processor is
  // the difference from now, which is one atomic store per switch and one read per question.
  //
  // A running total updated from outside cannot be kept straight against the reset a switch has to
  // do: the reset is two writes, and a total accumulated between them is charged to the incoming
  // thread rather than the outgoing one.
  std::atomic_uint_fast64_t quantumStart;

  // The next moment this processor has to be interrupted for a scheduling decision: the end of the
  // running thread's slice, or a time the scheduler asked to be brought back at. kNoDeadline when
  // it has asked for nothing.
  //
  // Per processor because the comparator is: a processor arms its own and nobody else can. The
  // timer queue in requestTimer() is the other half of what the local timer is armed for, and that
  // one is the machine's rather than this processor's.
  std::atomic_uint_fast64_t schedulerDeadline;

  // This processor's slice expiry, deferred out of its timer interrupt.
  //
  // One per processor rather than one for the machine. A deferred call can be queued to one
  // processor at a time -- the object is the queue node -- so a single shared one has the second
  // processor's request refused while the first still holds it. Every processor arms its own
  // comparator now, so those requests collide constantly, and a processor whose slice expiry was
  // refused keeps its thread until something else happens to ask the scheduler to look.
  Dpc sliceExpiredDpc;

  // Microseconds this processor has spent in its idle thread. Charged where every other thread is
  // charged, in selectThread, and kept here rather than on the system process the idle thread
  // belongs to: an idle machine would otherwise report the kernel consuming all of it.
  std::atomic_uint_fast64_t idleMicroseconds;

  // The identity of the process whose thread this processor is running, or kIdleProcessor while it
  // is idle.
  //
  // An identity rather than anything that reaches the process, because whoever reads this is
  // looking at another processor's control block: what runs there can be torn down while the read
  // is in flight, and a number cannot be freed underneath one. It is what lets a reader charge the
  // quantum a thread is in the middle of, which is otherwise invisible -- a thread nothing preempts
  // is a thread nothing has ever charged.
  std::atomic_uint_fast64_t runningProcessId;

  // A lock rather than this processor's exclusive access, so that a processor with nothing left
  // can empty every other processor's magazine before it reports being out of memory. Uncontended
  // in the fast path, which is the only path that matters.
  Spinlock pageMagazineLock;
  physaddr_t pageMagazine[kPageMagazineCapacity];
  unsigned pageMagazineCount;

  Spinlock heapMagazineLock;
  HeapMagazine heapMagazines[kHeapClassCount]{};

  void *tss;

  // The I/O port ranges currently reachable from ring three on this processor, which is what the
  // task state segment's bitmap has been opened for. A copy rather than a pointer to the process
  // that was granted them: taking them back is done on the way out of that process, and by then it
  // may be being torn down.
  IoPortRange ioPortRanges[kMaxIoPortRanges];
  unsigned ioPortRangeCount;

  // Where a system call from ring three lands, and where it parks the user stack pointer while it
  // builds its frame. The syscall instruction switches no stack of its own, so the entry stub does
  // it by hand out of these. Unused on aarch64, where the exception vectors get sp_el1 from the
  // processor.
  void *kernelStack;
  void *userStack;

  unsigned number;

  // How the interrupt controller names this processor, which is what one processor interrupts
  // another by. The local APIC identifier on x86-64 and the affinity in MPIDR_EL1 on aarch64, which
  // is why it is wider than either architecture's own field: the ARM one is four affinity levels
  // and does not fit in a byte.
  uint64_t apicId;
};

ProcessorControlBlock *currentPcb();

// Asks the scheduler to look again at what every processor is running. Called from the timer
// interrupt, which is what makes a quantum expiring mean something: without it a thread is only
// ever preempted at the moment another one becomes ready, so two threads of the same priority never
// take turns.
//
// It defers to a deferred procedure call rather than deciding on the spot. The timer interrupt runs
// at timer level and the scheduler's lock is a dispatch level lock, and raising from the one to the
// other is a panic rather than a wait.
void reschedule();

// How many threads are on a run queue. For the report an idle machine makes about itself: a thread
// that says it is ready while this is zero is one the scheduler has lost, which is a different
// fault from a thread that is queued and not being chosen.
size_t queuedThreadCount();

// The thread the caller is, and the process it belongs to. Both are read from the control block in
// a single instruction, which is what makes them the caller's own rather than some processor's.
//
// Spelling either as currentPcb()->currentThread is two steps -- fetch this processor's block, then
// read the field -- and a thread preempted between them resumes on another processor and finishes
// the read against the block it started on, which by then names whatever is running there. That is
// a wrong answer rather than a stale one, and every system call handler asks this question at
// passive level, where it can be preempted.
Process *currentProcess();
Thread *currentThread();

int idleThread(void *context);
void ipiCall(IpiFunction function, void *context = nullptr);
void invokeScheduler(int number);
void kernelThreadStart();
ProcessorControlBlock *pcb(int number);

// No deadline at all, which is further away than any time the machine can reach.
constexpr uint64_t kNoDeadline = UINT64_MAX;

// Asks for the machine's timer queue to be looked at no later than the given time, which is
// absolute. Any processor may ask; the boot processor is what answers, so this is a deferred
// procedure call rather than a register write.
void requestTimer(uint64_t microseconds);

// Asks for *this* processor to be interrupted for a scheduling decision no later than the given
// absolute time, which is what the end of a thread's slice is. Nothing is deferred: a processor's
// comparator is its own to program, so this is the register write it takes.
//
// Only ever sooner. A deadline later than the one this processor already has is already covered by
// it, and moving it out would drop whatever asked for the earlier one.
void requestPreemption(uint64_t microseconds);

// What a slice running out comes to, which is the scheduler looking again. Named here because each
// processor's control block holds the deferred call that reaches it.
void sliceExpired(void *context);

// Records where a trap from user mode should land. The processor reads this out of the task state
// segment on the privilege change, so it has to name the incoming thread's kernel stack before that
// thread can run.
void setKernelStack(void *top);

// Opens the I/O ports `process` holds on this processor and closes whatever the last one held.
// Called on every thread switch, because permission follows the process and a processor runs
// several; a null process, which is what a kernel thread amounts to here, closes all of them.
//
// Nothing on aarch64, which has no I/O space and grants none.
void setIoPortPermissions(Process *process);

// Destroys the running thread. Used by the fault handlers, which have no better way to unwind out
// of a thread that has done something the kernel cannot let it continue past, and by the trap
// return, which is where a thread that was asked to terminate finds out.
//
// It does not return. The thread is handed to the reaper and asks to be descheduled, and halts
// until the scheduler takes it: what is left of it is freed from a stack that is not this one.
[[noreturn]] void terminateCurrentThread();

// The processors this kernel is running on, and how many of them there are. Filled in as each one
// comes up; a processor's own block is reached through currentPcb() rather than through these.
extern uint_fast32_t NumProcessors;
extern std::vector<ProcessorControlBlock *> *Processors;

// Whether the page allocator may keep pages in the control blocks above. False until the boot
// processor has one: currentPcb() reads a register that initializeKernel programs, and
// archPrepareKernelAddressSpace allocates before then.
extern bool PageMagazinesEnabled;
} // namespace desktop::kernel

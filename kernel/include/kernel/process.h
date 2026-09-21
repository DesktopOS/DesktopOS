/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Process manager
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <arch/context.h>
#include <atomic>
#include <base/system/handle.h>
#include <base/system/process.h>
#include <boost/intrusive/list.hpp>
#include <kernel/memory.h>
#include <kernel/object.h>
#include <kernel/semaphore.h>
#include <kernel/timer.h>
#include <list>
#include <memory>
#include <string>
#include <vector>

namespace desktop::kernel {
class HandleTable;
class Process;
class Thread;
struct WaitBlock;

typedef boost::intrusive_ptr<Process> ProcessRef;
typedef int (*ThreadFunction)(void *context);
typedef boost::intrusive_ptr<Thread> ThreadRef;

// One run of I/O ports a process may reach from ring three. Meaningful only on x86-64; nothing
// grants one on aarch64, which has no I/O space.
struct IoPortRange {
  uint32_t base;
  uint32_t count;
};

// How many separate runs one process may hold. Four is more than the drivers here ask for -- the
// PS/2 controller's two registers are one run -- and a fixed bound is what keeps loading them into
// a task state segment a cost the thread switch can pay.
inline constexpr unsigned kMaxIoPortRanges = 4;

// Declared ahead of Thread, which befriends it, because an attribute has to appear on a function's
// first declaration and a friend declaration is not one. What it does is described where the rest
// of the kernel's own interface is, in internal/kernel.h.
[[noreturn]] void terminateCurrentThread();

// The list of live processes, which is how something looking for one to end finds them. Intrusive,
// so that joining and leaving it cannot fail for want of memory at exactly the moment there is
// none. Its own lock, taken by nothing else, and never held while a process is acted on: a walk
// takes a reference and lets go of the lock before doing anything with it.
struct ProcessLiveTag;
using ProcessHook = boost::intrusive::list_base_hook<boost::intrusive::tag<ProcessLiveTag>>;

// A thread's place in the list of the threads its process has. Declared here rather than beside the
// other two thread hooks below, because Process holds the list and is declared first.
struct ThreadProcessTag;
using ThreadProcessHook = boost::intrusive::list_base_hook<boost::intrusive::tag<ThreadProcessTag>>;
using ProcessThreads =
    boost::intrusive::list<Thread, boost::intrusive::base_hook<ThreadProcessHook>>;

class Process : public Object, public ProcessHook {
public:
  // What a handle to one of these permits. HandleTable::lookup reads it off this, so a handler that
  // resolved a process can only check a process's rights.
  using Rights = ProcessRights;

  ObjectType type() const override { return ObjectType::kProcess; }

  enum class Priority : int_fast8_t { kIdle = 0, kLow = 2, kNormal = 4, kHigh = 6, kCritical = 8 };

  // How far through dying a process is. kExiting is the window between something asking for the
  // process to end and the last of its threads reaching the reaper: no new thread may be created in
  // it, but the ones it has are still unwinding and still need everything they are holding. kExited
  // is what a process is once teardown has run -- an exit code and nothing else, kept only for as
  // long as a handle names it.
  enum class State { kRunning, kExiting, kExited };

  ~Process();

  // Creates the system process, which owns no image and shares the kernel's address space. Only
  // the first process may be created this way.
  static ProcessRef createSystemProcess();

  // Creates an empty process: an address space with nothing in it, a handle table of its own, and
  // no threads. An image, a stack and a thread go in afterwards, through the address space and
  // through Thread::create, so that what the kernel does to start the first program and what a
  // loader will do to start every other one are the same steps.
  static ProcessRef create(const std::string &name, unsigned parentId = 0);

  // The system process, which is the kernel. It is created once at boot and never collected, so
  // this is a bare pointer: it is what a processor falls back to when the process it was running is
  // taken apart underneath it.
  static Process *system();

  // Returns the running address space with the lowest process ID above `after`,
  // setting `id`, or null at the end. Takes its reference under the live-list lock
  // to prevent teardown between selection and acquisition.
  static AddressSpaceRef nextRunningSpace(uint64_t after, uint64_t &id);

  // The live process holding the most memory of its own, or null when there is nothing worth
  // killing. Skips the system process, which has no address space of its own and cannot be exited,
  // and anything already on its way out.
  //
  // Ranked by what ending it would actually return rather than by what it is using: a shared page
  // counts in every address space that maps it and ending one of them returns none of it, and a
  // page held compressed is one the process is not using at all and would still give back.
  static ProcessRef largest();

  // Every process, oldest first, beginning at identity `after` and stopping when `count` entries
  // have been written. Answers how many that was.
  //
  // The kernel is first and comes from system() rather than from the live list, which it never
  // joins. Everything else is the list in the order it was built, which is ascending identity
  // because creation is a push_back and identities come off one counter -- so `after` is a position
  // rather than a search key, and a caller resumes with one past the last it was told about.
  //
  // It fills the shape the system call reports rather than one of its own. The fields would be the
  // same either way, and a second struct would be a second place to add the next one.
  static size_t list(uint64_t after, desktop::ProcessListEntry *into, size_t count);

  // The threads of the process `id` names, in the order they were created. False for an identity no
  // live process has.
  //
  // Two steps rather than one, and the split is the point: the process is found under the live
  // list's lock and a reference taken, and it is asked for its threads only once that lock is
  // dropped. A thread list is guarded by the process's own lock, and taking that one inside the
  // live list's would be a new ordering rule the rest of the kernel does not have.
  static bool listThreads(uint64_t id, uint64_t after, desktop::ThreadListEntry *into, size_t count,
                          size_t &reported);

  // The memory this process runs in. Every process has one from the moment it is created, including
  // the system process, whose address space is the one boot built. Throws once teardown has
  // released it, which is reachable only through a handle to a process that has already exited.
  AddressSpace &addressSpace() const;

  // Ends the process with the given exit code: every thread is asked to terminate, and the last one
  // to reach the reaper runs teardown. The first caller decides the code; a second call is a no-op,
  // so a thread faulting while an exit is already under way does not rewrite the reason.
  //
  // It returns without waiting. The caller may be one of the threads being terminated, which cannot
  // wait for itself.
  void exit(long code);

  // The code the process ended with, meaningful once the state is kExited.
  long getExitCode() const;
  State getState() const;

  unsigned getId();
  unsigned getParentId();

  // The name of the image this process was built from, for diagnostics. It does not identify the
  // process -- the id does that -- and nothing requires it to be unique.
  const std::string &getImageName() const;

  // The physical address of this process's level 4 page table, which is what the scheduler loads
  // into cr3 when it switches to one of its threads.
  physaddr_t getPageDirectory() const;

  // This process's handles. A handle holds a reference to the object it names, so this is what
  // keeps a kernel object alive on a process's behalf, and every entry is released when the
  // process is. It is reached through a reference because the table is internal to the kernel.
  HandleTable &handles();

  Priority getPriority();
  bool isSystem();
  void setPriority(Priority priority);

  // Lets this process reach `count` I/O ports from `base`. False when the range would be the fifth,
  // which is the only way it fails; overlapping and repeated grants are accepted and cost a slot
  // each. The grant lasts for the life of the process and there is no way to give one back.
  //
  // The ports are opened on every processor before this returns, this one included, so a thread of
  // the same process running elsewhere can use them the moment the caller does.
  bool grantIoPorts(uint32_t base, uint32_t count);

  // What has been granted, read by the thread switch on whatever processor is about to run one of
  // this process's threads. Appended to and never otherwise changed, which is what lets the switch
  // read it at dispatch level without taking this object's lock: an entry is published by the store
  // to the count, and an entry the count covers never moves.
  unsigned ioPortRangeCount() const { return ioPortRangeCount_.load(std::memory_order_acquire); }
  IoPortRange ioPortRange(unsigned index) const { return ioPortRanges_[index]; }

  // How many threads this process has. Kept as a count of its own rather than read off threads_,
  // because that list is guarded by this object's lock and the walk that wants the number is
  // holding the live list's -- and nesting the two to get one integer would be a new ordering rule
  // the rest of the kernel does not have. Maintained under the lock addThread and removeThread
  // already take.
  uint32_t getThreadCount() const { return threadCount_.load(std::memory_order_relaxed); }

  // Microseconds this process's threads have had a processor, threads that have since ended
  // included. It is a total of its own rather than a sum over the live ones, because a program that
  // spawned a thousand short-lived threads still has to be able to say what it spent.
  uint64_t getProcessorMicroseconds() const {
    return processorMicroseconds_.load(std::memory_order_relaxed);
  }

private:
  friend class Thread;

  // The reaper, which is where a process is taken apart. Declared in private/process.h.
  friend int reaperThread(void *context);

  // Writes state_ and the address-space counters directly, so that what largest() ranks is the
  // test's and not whatever the machine was doing. Declared in process/largest_test.cpp.
  friend void processLargestSelfTest();

  // The address space and the handle table are built by the caller and moved in, so that a process
  // that cannot be given either is one that was never created rather than one that has to be taken
  // apart again.
  Process(unsigned id, unsigned parentId, const std::string &name, AddressSpaceRef addressSpace,
          std::unique_ptr<HandleTable> handles);

  // The threads of this process, registered by the thread constructor and removed as each one is
  // terminated -- never by ~Thread. A thread is taken out of the list while it still holds
  // references, so a pointer found here always names a live object and threads() can safely take a
  // reference to one. They are raw for the reason the address space's regions are: a thread holds a
  // reference to its process, and holding one back would be a cycle nothing collects.
  void addThread(Thread *thread);

  // Takes the thread out of the list. Called by the reaper once the thread is no longer running
  // anywhere; whether it was the last one is teardown's question, asked under the same lock.
  void removeThread(Thread *thread);
  std::vector<ThreadRef> threads();

  // Gives up everything the process was holding: every handle, and the address space with every
  // page and every reservation in it. Run by the reaper once the process has no threads left, so
  // that no processor is executing in the address space being released.
  void teardown();

  // Fills one entry from a process. Static because the kernel's own entry is built from system(),
  // which is not on the live list at all.
  static void describe(Process &process, desktop::ProcessListEntry &into);
  static void describe(Thread &thread, desktop::ThreadListEntry &into);

  AddressSpaceRef addressSpace_;
  long exitCode_;
  std::unique_ptr<HandleTable> handles_;
  unsigned id_;
  unsigned parentId_;
  std::string imageName_;
  Priority priority_;
  State state_;

  // Intrusive for the reason the live list is: joining it and leaving it must not need memory. A
  // thread leaves this one from the reaper, which is where the memory of everything an
  // out-of-memory kill ended comes back, and it is the last place that should be unable to proceed
  // for want of some.
  ProcessThreads threads_;
  std::atomic<uint32_t> threadCount_ = 0;
  std::atomic_uint_fast64_t processorMicroseconds_ = 0;

  IoPortRange ioPortRanges_[kMaxIoPortRanges] = {};
  std::atomic<unsigned> ioPortRangeCount_ = 0;
};

// A thread's place on a run queue, and its place in the list of threads the reaper has still to
// finish with. The third, for the list its process keeps, is declared above Process, which holds
// that one. Intrusive for the reason the live list is, and more sharply: the scheduler
// queues a thread from the switch stub, where there is no caller to unwind an exception to, and
// hands a dead one over from the incoming thread's stack. Neither may fail for want of memory, and
// both run at the moment there is least of it -- everything an out-of-memory kill ends passes
// through the two of them.
//
// Two hooks rather than one. A thread is on at most one of the lists at a time, because what the
// reaper is handed has already left every queue, but that is a property of the state machine rather
// than of the lists; a hook apiece is what makes each list check it rather than assume it.
struct ThreadQueueTag;
struct ThreadReapTag;
using ThreadQueueHook = boost::intrusive::list_base_hook<boost::intrusive::tag<ThreadQueueTag>>;
using ThreadReapHook = boost::intrusive::list_base_hook<boost::intrusive::tag<ThreadReapTag>>;

class Thread : public Object,
               public ThreadProcessHook,
               public ThreadQueueHook,
               public ThreadReapHook {
public:
  // What a handle to one of these permits. HandleTable::lookup reads it off this, so a handler that
  // resolved a thread can only check a thread's rights.
  using Rights = ThreadRights;

  ObjectType type() const override { return ObjectType::kThread; }

  enum class Priority { kIdle = -8, kLow = -3, kNormal = 0, kHigh = 3, kCritical = 8 };

  // How soon a thread wants a processor back, which is a separate question from how much of one it
  // is entitled to. It selects the length of the slice the fair scheduler hands out: a shorter
  // slice puts the thread's virtual deadline nearer, so it is chosen sooner and more often without
  // being given any more processor time overall. See kernel/scheduling-design.md.
  enum class Latency { kInteractive, kNormal, kBackground };

  enum State {
    kWaitCommitted = 0,
    kWaiting = 1,
    kTerminating = 2,
    kCreating,
    kReady,
    kRunning,
    kSuspended,
    kTerminated,
    kWaitAborted,
    kWaitProcessing,
  };

  ~Thread();

  // Marks a thread that received a pager packet, cleared on its next portWait.
  // Such threads cannot wait for pager-backed user memory during syscalls, avoiding
  // self-deadlock. The restriction applies even to unrelated pagesets.
  bool servicingPager() const { return servicingPager_; }
  void setServicingPager(bool servicing) { servicingPager_ = servicing; }

  // Whether this thread is inside a MemoryReserve::Region, and so may take the pages the physical
  // allocator holds back. Counted rather than a flag because the regions nest: tearing a process
  // down opens one, and every handle it closes destroys an object that opens another.
  bool holdingMemoryReserve() const { return memoryReserve_ != 0; }
  void enterMemoryReserve() { ++memoryReserve_; }
  void leaveMemoryReserve() { --memoryReserve_; }

  // Charges this thread, and the process it belongs to, for a quantum that has ended.
  //
  // One method rather than two adds at the call site, so that the pairing is in one place: the two
  // totals answer different questions -- what a thread has spent and what a program has -- and
  // neither can be derived from the other, so they must not be able to drift apart.
  void charge(uint64_t microseconds);

  // Microseconds this thread has had a processor. It excludes the quantum it is in the middle of,
  // which is charged when it gives the processor up.
  uint64_t getProcessorMicroseconds() const {
    return processorMicroseconds_.load(std::memory_order_relaxed);
  }

  // Creates a kernel thread of the process the caller is running in, beginning at `address` with
  // `context` in its first argument.
  static ThreadRef create(ThreadFunction address, void *context = nullptr);

  // Creates a thread of `process`, beginning at `entryPoint` in ring three with `stackTop` in the
  // stack pointer and `argument` in the first argument register.
  //
  // The kernel allocates no stack. A thread's stack is memory in the address space like any other,
  // which whoever creates the thread has already placed and knows the extent of; the kernel would
  // have to guess at both the size and the address.
  static ThreadRef create(const ProcessRef &process, void *entryPoint, void *stackTop,
                          void *argument = nullptr);

  static ThreadRef current();
  uint_fast8_t getAbsolutePriority();
  unsigned getId();
  Priority getPriority();
  Latency getLatency();
  ProcessRef getProcess();

  // The same, without taking a reference. For callers that are the thread itself, or are holding it
  // some other way, and would otherwise pay two atomic operations to look at something that cannot
  // go away underneath them: a thread holds its process, so this is live for as long as the thread
  // the caller already has is.
  Process *process() const { return process_.get(); }
  State getState();
  void setPriority(Priority priority);

  // Sets how soon this thread wants a processor back. Takes effect at the start of its next slice,
  // which is what keeps a thread from shortening its deadline over and over to stay selected.
  void setLatency(Latency latency);

  // The base of fs while this thread is in ring three, which is where the C library keeps its
  // thread control block and everything reached through it -- errno, the stack guard, and every
  // thread local. It is set once from a system call and restored on every switch to this thread,
  // because fs is per processor and the scheduler is what moves a thread between them.
  void setThreadPointer(void *address);

  // What a thread parked on a futex is woken through. Counting rather than broadcast, and one per
  // thread rather than one per futex, because a waker signals with the bucket lock already given
  // up: a wake that arrives before the thread reaches its wait is remembered by the count.
  Semaphore &futex();
  void start();

  friend void asmoffsets();
  friend class Process;
  friend void sleep(uint64_t minTime, uint64_t maxTime);
  friend void terminateCurrentThread();
  friend class Object;

private:
  friend void waitHandoffSelfTest();
  Thread(unsigned id, Process *process, ThreadFunction address, void *context, void *entryPoint,
         void *stackTop);
  void addToRunQueue();
  void *kernelStackTop() const;
  void prepareKernelStack();
  int processWaitBlocks(bool abandonAll);

  // Asks a thread that is not the caller to terminate, and pushes it towards the point where it
  // will. The thread kills itself from its own context, at the return to ring three: nothing else
  // can unwind whatever kernel work it is in the middle of, or run its destructor's worth of
  // teardown from a stack it is not standing on.
  void requestTerminate();

  // Publishes the thread the scheduler stub has just switched off. Called from the stub itself,
  // from the instruction after the incoming stack pointer is loaded, because every transition it
  // makes hands the outgoing thread to somebody who will act on its kernel stack: another processor
  // resuming it, or the reaper freeing it. Neither may happen while this processor is still on it.
  static void completeSwitch();
  static void selectThread();

  // The fair scheduler, which reaches into the state below and so lives here rather than beside the
  // queue helpers in process/thread.cpp.
  //
  // eligible() is whether a thread has had no more than its share; pickFair() is which thread a
  // level runs next; levelOf() is the level a thread is counted against; joinFair(), leaveFair()
  // and chargeFair() keep a level's competitor count and virtual clock straight as threads arrive,
  // block and are charged. schedule() decides whether anything queued should take a processor away
  // from what is running on it.
  static bool eligible(const Thread &thread);
  static Thread *pickFair(int level);
  static int levelOf(Thread &thread);
  static void joinFair(Thread &thread, int level);
  static void leaveFair(Thread &thread);
  static void chargeFair(Thread &thread, uint64_t elapsed);
  static void schedule();

  // Quantum expiry, deferred out of the timer interrupt. A friend rather than a member because a
  // deferred call is named by a function pointer, and the queue that holds it is not the
  // scheduler's to know about.
  friend void sliceExpired(void *context);
  [[noreturn]] void terminateSelf();

  std::list<WaitBlockRef> awaiting_;

  // The first argument the thread begins with, in rdi. A kernel thread is handed it by the entry
  // trampoline; a user thread finds it already in the register the trap return restores.
  void *context_;

  // Where the thread begins executing in ring three, and the stack pointer it begins with. Both are
  // null in a kernel thread, which starts at function_ instead.
  void *entryPoint_;

  ThreadFunction function_;
  SemaphoreRef futex_;
  unsigned id_;
  uintptr_t *kernelStackBase_;
  uintptr_t *kernelStackPointer_;
  static constexpr unsigned kMKernelStackPages = 4;
  std::shared_ptr<NvContext> nvContext_;
  Priority priority_;
  ProcessRef process_;

  int returnCode_;
  void *threadPointer_;
  TimerRef timer_;
  std::atomic_uint_fast64_t processorMicroseconds_ = 0;
  void *userStackTop_;
  std::atomic<uint32_t> state_;

  // Whether this thread is answering a pager request. Read and written only by the thread itself,
  // so it needs neither a lock nor an atomic.
  bool servicingPager_ = false;

  // How many memory reserve regions this thread has open. Written only by the thread itself; read
  // by it and, for an allocation made from an interrupt or a DPC, by whatever ran on top of it.
  unsigned memoryReserve_ = 0;

  // Set by requestTerminate, from any processor, and tested by the trap return in assembly on the
  // way back to ring three. A byte rather than a flag inside state_ because the two answer
  // different questions and the trap return has to be able to ask this one without a lock.
  std::atomic<bool> terminate_;

  // The fair scheduler's state, all of it covered by the scheduler lock.
  //
  // Virtual runtime is the service this thread has had, measured on its level's virtual clock
  // rather than on the wall: with every thread on a level weighted the same, a microsecond of a
  // processor advances the thread by a microsecond and the level by a microsecond divided by how
  // many threads are competing for it. A thread is eligible when it has had no more than its share,
  // which is when its virtual runtime has not passed the level's virtual time.
  //
  // The deadline is where the current slice ends. It is set when the thread joins a level and
  // renewed when a slice is used up, and it is what selection orders by.
  uint64_t virtualRuntime_ = 0;
  uint64_t virtualDeadline_ = 0;
  uint64_t slice_;
  Latency latency_;

  // The level this thread is counted against, which is not always what its priority says now: a
  // priority changed while the thread is competing must not take it out of a level it was never
  // added to. It is kept after the thread stops competing, so that rejoining the same level can
  // tell itself apart from arriving at a new one, and is -1 for a thread that has never competed.
  int fairLevel_ = -1;
  bool competing_ = false;

#ifdef DBG
  // One-shot injection at wait commit, owned by this thread. False delays its scheduler IPI.
  bool (*waitCommitTestHook_)(void *) = nullptr;
  void *waitCommitTestContext_ = nullptr;
#endif
};

#ifdef DBG
// Which process an out-of-memory kill would end. Reaching Process::largest() from user space means
// emptying the machine, so the ranking is checked here instead. Defined in
// process/largest_test.cpp.
void processLargestSelfTest();

// That a thread outranking everything running reaches a processor without waiting out the minimum
// quantum. No system call sets a priority, so the arrangement this needs cannot be built from user
// space. Defined in process/wakeup_test.cpp.
void wakeupPreemptionSelfTest();

// That a level divides a processor evenly between threads that ask for the same thing, and serves a
// thread that asked for a short slice promptly. Neither is reachable from user space, which has no
// system call for a priority or a latency. Defined in process/fair_test.cpp.
void fairSchedulingSelfTest();
#endif
} // namespace desktop::kernel

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Process manager
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <arch/context.h>
#include <atomic>
#include <base/system/exception.h>
#include <base/system/handle.h>
#include <base/system/process.h>
#include <boost/intrusive/list.hpp>
#include <kernel/account.h>
#include <kernel/attention.h>
#include <kernel/memory.h>
#include <kernel/object.h>
#include <kernel/placement.h>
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
class Vcpu;
struct WaitBlock;

typedef boost::intrusive_ptr<Process> ProcessRef;
typedef int (*ThreadFunction)(void *context);
typedef boost::intrusive_ptr<Thread> ThreadRef;

// A range of I/O ports a process may access from ring three. x86-64 only; aarch64 has no I/O space.
struct IoPortRange {
  uint32_t base;
  uint32_t count;
};

// Maximum ranges per process. Four is more than any driver needs (the PS/2 controller's two
// registers are one range), and a fixed bound keeps loading them into the TSS cheap enough for a
// thread switch.
inline constexpr unsigned kMaxIoPortRanges = 4;

// Declared before Thread, which befriends it, because an attribute must appear on a function's
// first declaration and a friend declaration does not count. Documented in internal/kernel.h.
[[noreturn]] void terminateCurrentThread();

// The list of live processes, used to find one to end. Intrusive, so joining and leaving cannot
// fail for lack of memory. It has its own lock, which is never held while acting on a process: a
// walk takes a reference and releases the lock first.
struct ProcessLiveTag;
using ProcessHook = boost::intrusive::list_base_hook<boost::intrusive::tag<ProcessLiveTag>>;

// A thread's link in its process's thread list. Declared here rather than with the other thread
// hooks because Process holds the list and is declared first.
struct ThreadProcessTag;
using ThreadProcessHook = boost::intrusive::list_base_hook<boost::intrusive::tag<ThreadProcessTag>>;
using ProcessThreads =
    boost::intrusive::list<Thread, boost::intrusive::base_hook<ThreadProcessHook>>;

class Process : public Object, public ProcessHook {
public:
  // Rights a handle to a process can carry. HandleTable::lookup reads the type from here.
  using Rights = ProcessRights;

  ObjectType type() const override { return ObjectType::kProcess; }

  // The base level of the process's threads; see "Priority" in kernel/scheduling.md. kCritical is
  // the kernel's own, and the rest match desktop::ProcessPriority.
  enum class Priority : int_fast8_t {
    kIdle = 0,
    kLow = 2,
    kNormal = 4,
    kAboveNormal = 5,
    kHigh = 6,
    kCritical = 8
  };

  // Lifecycle. kExiting lasts from the exit request until the last thread reaches the reaper: no
  // new threads may be created, but existing ones are still unwinding and need their resources.
  // kExited is after teardown, leaving only the exit code, kept while a handle refers to the
  // process.
  enum class State { kRunning, kExiting, kExited };

  ~Process();

  // Creates the system process, which owns no image and shares the kernel's address space. Only
  // the first process may be created this way.
  static ProcessRef createSystemProcess();

  // Creates an empty process: an empty address space, its own handle table, and no threads. The
  // image, stack and thread are added afterwards through the address space and Thread::create, so
  // the kernel starts the first program with the same steps a user-mode loader uses for every
  // other.
  static ProcessRef create(const std::string &name, uint64_t parentId = 0);

  // The system process (the kernel). Created once at boot and never destroyed, so a raw pointer is
  // safe. Processors fall back to it when the process they were running is destroyed.
  static Process *system();

  // Returns the running address space with the lowest process ID above `after`,
  // setting `id`, or null at the end. Takes its reference under the live-list lock
  // to prevent teardown between selection and acquisition.
  static AddressSpaceRef nextRunningSpace(uint64_t after, uint64_t &id);

  // Fills `into` with the address space of every running process but the system process, for the
  // compression sweep to order. Referenced under the live-list lock, as nextRunningSpace does.
  static void sweepSpaces(std::vector<AddressSpaceRef> &into);

  // The live process in the lowest band (processSetBand) owning the most memory, or null if there
  // is nothing worth killing. Skips the system process, which has no address space of its own and
  // cannot exit, processes already exiting, essential ones and ones that hold nothing.
  //
  // Ranked by what ending it would free, not by what it uses: shared pages count in every address
  // space that maps them and ending one frees none of them, while compressed pages are not in use
  // but would be freed.
  static ProcessRef largest();

  // Writes every live process to the log with the state of each of its threads, and each kernel
  // stack a stopped thread is on, once for all the threads on it: what a machine whose user space
  // has stopped was doing (kernel/watchdog.md#a-stopped-user-space). At passive level. Small enough
  // to fit in what a panic keeps of the log, and allocates nothing but the thread lists it reads.
  static void reportThreads();

  // Writes entries for every process with an ID of at least `after`, oldest first, up to `count`,
  // and returns how many were written.
  //
  // The kernel comes first, from system(), since it is never on the live list. The rest follow the
  // list, which is in ascending ID order (creation appends and IDs come from one counter), so
  // `after` works as a resume position: pass one past the last ID received.
  //
  // Fills the system call's struct directly rather than an internal one, to avoid a second struct
  // to keep in sync.
  static size_t list(uint64_t after, desktop::ProcessListEntry *into, size_t count);

  // Lists the threads of process `id` in creation order. Returns false if no live process has that
  // ID.
  //
  // The process is found and referenced under the live list's lock, and its threads are read after
  // that lock is released. The thread list is guarded by the process's own lock, and nesting it
  // inside the live list's would add a lock ordering rule.
  static bool listThreads(uint64_t id, uint64_t after, desktop::ThreadListEntry *into, size_t count,
                          size_t &reported);

  // The process's address space. Every process has one from creation, including the system process
  // (the one boot built). Only for a process that cannot be torn down while the reference is used:
  // the caller's own, one still being built, or one a running thread belongs to. Teardown releases
  // it when the last thread exits, on whichever processor that is, and this throws afterwards;
  // through a handle to a process that may be ending, use addressSpaceRef(), since teardown can
  // free the address space under the reference this returns.
  AddressSpace &addressSpace() const;

  // What the process pays for pagesets with, or null once teardown has released its address space
  // (the account is closed by then anyway). Safe on a process exiting concurrently, unlike
  // addressSpace().
  MemoryAccountRef account();

  // Ends the process with the given exit code: every thread is asked to terminate, and the last to
  // reach the reaper runs teardown. The first call sets the code; later calls do nothing, so a
  // thread faulting during an exit does not change the reason.
  //
  // Does not wait, since the caller may be one of the threads being terminated.
  void exit(long code);

  // The exit code, valid once the state is kExited.
  long getExitCode() const;
  State getState() const;

  // The process's object ID (see Object::id).
  uint64_t getId() { return id(); }
  uint64_t getParentId() const { return parentId_; }

  // When it was created, on the monotonic clock, in microseconds.
  uint64_t getCreated() const { return created_; }

  void fillInfo(ObjectInfo &info) override;

  // Name of the image the process was built from, for diagnostics. Not unique; the ID identifies
  // the process.
  const std::string &getImageName() const;

  // This process's handles. Each handle holds a reference to its object, and all are released with
  // the process. Returned by reference because HandleTable is internal to the kernel.
  HandleTable &handles();

  Priority getPriority();
  bool isSystem();

  // Moves every thread of the process to the level its own priority gives under the new base. A
  // thread created concurrently either starts at the new level or is moved with the rest.
  void setPriority(Priority priority);

  // Whether the out-of-memory sweep passes over it. See processSetEssential.
  bool isEssential() const { return essential_.load(std::memory_order_relaxed); }
  void setEssential(bool essential) { essential_.store(essential, std::memory_order_relaxed); }

  // Makes this the process the kernel starts: essential, and the machine restarts when it ends,
  // since nothing supervises it. See loadInitialProcess.
  void makeInitial();

  // Allows this process to access `count` I/O ports starting at `base`. Fails only when the process
  // already holds kMaxIoPortRanges ranges; overlapping and repeated grants are accepted and each
  // uses a slot. Grants last for the life of the process and cannot be revoked.
  //
  // The ports are opened on every processor before this returns, so other threads of the process
  // can use them immediately.
  bool grantIoPorts(uint32_t base, uint32_t count);

  // Granted ranges, read by the thread switch on whichever processor is about to run one of this
  // process's threads. Append-only, so the switch can read them at dispatch level without this
  // object's lock: an entry is published by the store to the count and never moves afterwards.
  unsigned ioPortRangeCount() const { return ioPortRangeCount_.load(std::memory_order_acquire); }
  IoPortRange ioPortRange(unsigned index) const { return ioPortRanges_[index]; }

  // Thread count. Kept separately from threads_ because that list is guarded by this object's lock,
  // and the code that needs the count holds the live list's lock; nesting them would add a lock
  // ordering rule. Updated under the lock addThread and removeThread already take.
  uint32_t getThreadCount() const { return threadCount_.load(std::memory_order_relaxed); }

  // Microseconds this process's threads have run, including threads that have exited.
  uint64_t getProcessorMicroseconds() const {
    return processorMicroseconds_.load(std::memory_order_relaxed);
  }

  // The thread with this ID, if it is one of this process's and has not yet been reaped.
  ThreadRef findThread(uint64_t id);

  // The address space, or null once teardown has released it. Unlike addressSpace(), safe on a
  // process ending concurrently, and the reference keeps it from being freed while it is used.
  AddressSpaceRef addressSpaceRef();

  // The rights kCurrentAddressSpace resolves with in this process: every right but kExecute unless
  // something that holds kExecute itself granted it with processSetAddressSpaceRights. The kernel
  // grants it to the one process it starts, the Loader. Changing this changes only the reserved
  // handle; handles and reservations already made through it keep the rights they were made with.
  AddressSpaceRights addressSpaceRights() const {
    return addressSpaceRights_.load(std::memory_order_relaxed);
  }
  void setAddressSpaceRights(AddressSpaceRights rights) {
    addressSpaceRights_.store(rights, std::memory_order_relaxed);
  }

  // Stops every thread of the process, including threads created while it lasts, until a matching
  // resume. Counted, so suspensions from several holders nest. See kernel/exceptions.md.
  void suspend();
  void resume();
  bool suspended() const { return suspensions_.load() != 0; }

  // One exception stage's channel: the end the kernel writes to, whether its exceptions may be
  // resumed, and for kProcess the thread that serves it. See kernel/exceptions.md.
  struct ExceptionStageRecord {
    // A Channel, the end the kernel writes to.
    ObjectRef channel;
    bool resumable = false;
    bool secondChance = false;
    uint64_t servingThread = 0;
  };

  // The process's attention object, which every process but the system process has from creation
  // until it is destroyed. See kernel/attention.md.
  const AttentionRef &attention() const { return attention_; }

  // Posts `events` to the attention object and ends the process if the action for one of them
  // does. A caller posting to its own process does not return then.
  void postAttention(uint32_t events);

  // Makes `to` the attention object kSignalChild is posted to once this process's exit code can be
  // read, replacing any earlier one; posts at once if it already can. See attentionReportExit.
  void reportExitTo(AttentionRef to);

  // Installs a stage's channel. False if the stage already has one whose reader is still open.
  bool setExceptionStage(desktop::ExceptionStage stage, ExceptionStageRecord record);

  // The stage's channel, or one with no channel if there is none or its reader has closed it.
  ExceptionStageRecord exceptionStage(desktop::ExceptionStage stage);

  // Names the routine whose accesses to pages a pager fails are recovered: those from [start, end)
  // go on at `recovery`. False if the process has named one, which it keeps. See
  // exceptionSetRecovery.
  bool setFaultRecovery(uintptr_t start, uintptr_t end, uintptr_t recovery);

  // Where a thread whose access at `pc` needed a page its pager failed goes on, or zero if the
  // failure is an exception.
  uintptr_t faultRecovery(uintptr_t pc) const {
    return (recovers_.load(std::memory_order_acquire) && (pc >= recoveryStart_) &&
            (pc < recoveryEnd_))
               ? recovery_
               : 0;
  }

private:
  friend class Thread;

  // The reaper, which destroys processes. Declared in private/process.h.
  friend int reaperThread(void *context);

  // Writes state_ and the address space counters directly, so largest() ranks the test's values
  // rather than the machine's. Declared in process/largest_test.cpp.
  friend void processLargestSelfTest();

  // Adds a kernel thread to a process of its own, so changing that process's priority moves no
  // kernel thread but the test's. Declared in process/priority_test.cpp.
  friend void prioritySelfTest();

  // The address space and handle table are created by the caller and moved in, so a failure to
  // create either means the process was never created, rather than half-built.
  Process(uint64_t id, uint64_t parentId, const std::string &name, AddressSpaceRef addressSpace,
          std::unique_ptr<HandleTable> handles, AttentionRef attention);

  // Adds a thread to this process's list. Raw pointers because a thread holds a reference to its
  // process, and a reference back would be an uncollectable cycle. So a thread never started, which
  // has no reference of its own, can be listed with no references left, on its way through ~Thread:
  // whoever takes a reference from the list does it with tryReference.
  void addThread(Thread *thread);

  // Removes a thread from the list, and returns whether it was there. Called by the reaper once the
  // thread is no longer running anywhere, and by ~Thread for one never started; teardown, which
  // each calls next, checks under the same lock whether it was the last.
  bool removeThread(Thread *thread);
  std::vector<ThreadRef> threads();

  // Releases everything the process holds: every handle, and the address space with all its pages
  // and reservations. Does nothing while threads remain, so no processor is executing in the
  // address space, the calling one included.
  void teardown();

  // Fills one list entry. Static because the kernel's entry comes from system(), which is not on
  // the live list.
  static void describe(Process &process, desktop::ProcessListEntry &into);
  static void describe(Thread &thread, desktop::ThreadListEntry &into);

  AddressSpaceRef addressSpace_;
  long exitCode_;
  std::unique_ptr<HandleTable> handles_;
  AttentionRef attention_;

  // Where teardown posts kSignalChild: the launcher's attention object. Under lock_, and taken by
  // teardown in the same critical section that sets exitReportable_, so a report set afterwards
  // posts itself. That is once the exit code can be read, which is well after the move to kExited:
  // a launcher told before then would find nothing to collect, and hear nothing more.
  AttentionRef exitReport_;
  bool exitReportable_ = false;
  uint64_t parentId_;
  const uint64_t created_;
  std::string imageName_;

  // Written under the scheduler lock; atomic because getAbsolutePriority and describe read it
  // without it.
  std::atomic<Priority> priority_;
  State state_;

  // Read by the out-of-memory sweep under LiveLock, and written without it.
  std::atomic<bool> essential_ = false;

  // Set once, before its first thread runs.
  bool initial_ = false;

  // Intrusive for the same reason as the live list: the reaper removes threads here, and it is
  // where memory from an out-of-memory kill is returned, so it must never need memory itself.
  ProcessThreads threads_;
  std::atomic<uint32_t> threadCount_ = 0;
  std::atomic_uint_fast64_t processorMicroseconds_ = 0;

  IoPortRange ioPortRanges_[kMaxIoPortRanges] = {};
  std::atomic<unsigned> ioPortRangeCount_ = 0;

  std::atomic<AddressSpaceRights> addressSpaceRights_ =
      AddressSpaceRights::kAll & ~AddressSpaceRights::kExecute;

  // Open process suspensions; see suspend(). Changed under lock_, read by Thread::stopWanted
  // without it.
  std::atomic<uint32_t> suspensions_ = 0;

  // One per ExceptionStage, under lock_. Released by teardown: a queued exception holds its thread,
  // which holds this process, so the kernel's end of each channel must not outlive the process's
  // threads.
  static constexpr size_t kExceptionStages = 3;
  ExceptionStageRecord exceptionStages_[kExceptionStages];

  // See setFaultRecovery. Written once, before recovers_ says they may be read, so a fault reads
  // them with no lock.
  std::atomic<bool> recovers_ = false;
  uintptr_t recoveryStart_ = 0;
  uintptr_t recoveryEnd_ = 0;
  uintptr_t recovery_ = 0;
};

// A thread's links on a run queue and on the reaper's list (the process thread list hook is
// declared above Process). Intrusive for the same reason as the live list, more strictly: the
// scheduler queues threads from the switch stub, where an exception has nowhere to go, and hands
// dead threads to the reaper from the incoming thread's stack. Neither may fail for lack of memory,
// and both run at the moment memory is scarcest, since everything an out-of-memory kill ends passes
// through them.
//
// Two hooks rather than one. A thread is only ever on one of these lists at a time, but that is a
// property of the state machine; separate hooks let each list check it rather than assume it.
struct ThreadQueueTag;
struct ThreadReapTag;
using ThreadQueueHook = boost::intrusive::list_base_hook<boost::intrusive::tag<ThreadQueueTag>>;
using ThreadReapHook = boost::intrusive::list_base_hook<boost::intrusive::tag<ThreadReapTag>>;

// The C++ runtime's exception globals, kept per kernel thread: the calling thread's slot for them,
// or null before the first thread runs, and the freeing of what a slot holds, for the thread's
// destructor. Not inline, since runtime/cxa_exception_storage.cpp, which uses them and declares
// them again, is compiled once for both build modes and must not depend on Thread's layout.
void **currentExceptionGlobals();
void freeExceptionGlobals(void *globals);

class Thread : public Object,
               public ThreadProcessHook,
               public ThreadQueueHook,
               public ThreadReapHook {
public:
  // Rights a handle to a thread can carry. HandleTable::lookup reads the type from here.
  using Rights = ThreadRights;

  ObjectType type() const override { return ObjectType::kThread; }

  enum class Priority { kIdle = -8, kLow = -3, kNormal = 0, kHigh = 3, kCritical = 8 };

  // How soon a thread wants the processor back, independent of how much processor time it gets. It
  // sets the slice length: a shorter slice puts the virtual deadline nearer, so the thread is
  // chosen sooner and more often without receiving more time overall. See kernel/scheduling.md.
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

  // Whether this thread is inside a MemoryReserve::Region and may use the pages the physical
  // allocator holds back. A count because regions nest: process teardown opens one, and each object
  // it destroys can open another.
  bool holdingMemoryReserve() const { return memoryReserve_ != 0; }
  void enterMemoryReserve() { ++memoryReserve_; }
  void leaveMemoryReserve() { --memoryReserve_; }

  // Charges this thread and its process for a quantum that has ended at `now`, and records that the
  // process ran then (AddressSpace::ran). One method keeps the two totals from drifting apart,
  // since neither can be derived from the other.
  void charge(uint64_t microseconds, uint64_t now);

  // Microseconds this thread has run, excluding the current quantum, which is charged when it gives
  // up the processor.
  uint64_t getProcessorMicroseconds() const {
    return processorMicroseconds_.load(std::memory_order_relaxed);
  }

  // Microseconds this thread has waited for a processor: from each time it was queued to run until
  // it ran. A guest's processor reports it as stolen time
  // (kernel/guests.md#the-paravirtual-interface).
  uint64_t delayMicroseconds() const { return delay_.load(std::memory_order_relaxed); }

  // The scheduler's, under its lock: the thread was queued to run, and was chosen to.
  void queued(uint64_t now) {
    if (!readySince_) {
      readySince_ = now;
    }
  }
  void chosen(uint64_t now) {
    if (readySince_) {
      delay_.fetch_add((now > readySince_) ? (now - readySince_) : 0, std::memory_order_relaxed);
      readySince_ = 0;
    }
  }

  // What the calling thread's total and its process's will be once its current quantum is charged:
  // each total plus the time since it was switched in. Read at dispatch level, so no switch can
  // charge the quantum between the reads and count it twice.
  static void runningTotals(uint64_t &thread, uint64_t &process);

  // Counts a system call this thread made. Called by the thread itself, at dispatch.
  void countSystemCall() {
    systemCalls_.store(systemCalls_.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
  }

  // System calls this thread has made, including ones that failed or have not returned.
  uint64_t getSystemCalls() const { return systemCalls_.load(std::memory_order_relaxed); }

  // What threadSetName set: `length` bytes, already validated and copied into kernel memory. A
  // control character is stored as '?', so a name printed in a log line cannot break it.
  void setName(const char *name, size_t length);

  // The name, terminated, into a buffer of kThreadNameSize bytes; empty if none was set.
  void copyName(char *into);

  // The same without the name's lock, for the processor running this thread at a level too high to
  // take it, such as the lockup watchdog's check in the timer interrupt. A running thread cannot be
  // destroyed under its own processor; a name being set meanwhile may come out a mix of the two.
  void copyNameUnlocked(char *into) const;

  // Creates a kernel thread in the caller's process, starting at `address` with `context` as its
  // argument.
  static ThreadRef create(ThreadFunction address, void *context = nullptr);

  // The kernel stack every thread has, committed at creation, which threadCreate charges for.
  static size_t kernelStackBytes();

  // The top of this thread's kernel stack, which runs down kernelStackBytes() from here.
  void *kernelStackTop() const;

  // Creates a thread of `process` that starts in ring three at `entryPoint`, with `stackTop` as its
  // stack pointer and `argument` in the first argument register.
  //
  // The kernel does not allocate a stack. The creator has already placed the stack in the address
  // space and knows its size and address.
  static ThreadRef create(const ProcessRef &process, void *entryPoint, void *stackTop,
                          void *argument = nullptr);

  static ThreadRef current();

  // Gives the rest of the calling thread's slice to the threads competing at its level, as
  // sched_yield does: its deadline moves a slice later, and the scheduler runs again if a thread at
  // its level or above is waiting. Returns at once otherwise. A thread at a lower level is never
  // given the processor this way, so a thread waiting for one to make progress blocks instead.
  static void yield();

  // The level the scheduler runs this thread at: its process's priority and its own, or the level
  // it has been raised to if that is higher (boost_).
  uint_fast8_t getAbsolutePriority();
  // The thread's object ID (see Object::id).
  uint64_t getId() { return id(); }

  void fillInfo(ObjectInfo &info) override;
  Priority getPriority();
  Latency getLatency();
  ProcessRef getProcess();

  // Like getProcess, without taking a reference. A thread holds its process, so the pointer is
  // valid for as long as the caller's reference to the thread.
  Process *process() const { return process_.get(); }
  State getState();

  // Sets the thread's priority relative to its process. A ready or running thread moves to its new
  // level at once, and a lowered thread running above one now queued is preempted; a waiting thread
  // joins the new level when it wakes.
  void setPriority(Priority priority);

  // Sets how soon this thread wants the processor back. Takes effect at the start of its next
  // slice, so a thread cannot keep moving its deadline earlier to stay selected.
  void setLatency(Latency latency);

  // The fs base in ring three, where the C library keeps the thread control block (errno, stack
  // guard, thread locals). Set by a system call and restored on every switch to this thread, since
  // fs is per processor.
  void setThreadPointer(void *address);

  // Wakes a thread parked in a futex wait or a channel call. A counting semaphore, one per thread,
  // because a waker signals after releasing the lock it found the thread under: a wake that arrives
  // before the thread starts waiting is kept in the count. A thread is in at most one such wait,
  // and both kinds treat a wake they cannot account for as spurious and check their condition
  // again.
  Semaphore &parking();
  void start();

  // Says that the calling thread is about to block, from here until it does or this is destroyed.
  // Its processor is as good as free, so a thread it wakes meanwhile is left for that processor
  // rather than given another one; see "Handing a processor over" in kernel/scheduling.md.
  //
  // A wait that blocks ends the declaration. If none did, destruction runs the scheduler for
  // whatever the declaration left queued.
  class Handoff {
  public:
    Handoff();
    ~Handoff();

    Handoff(const Handoff &) = delete;
    Handoff &operator=(const Handoff &) = delete;

  private:
    Thread *thread_;
  };

  // Raises `owner`, the thread holding a lock the calling thread is about to wait for, to the
  // calling thread's level until this is destroyed, and whatever thread `owner` waits for this way
  // in turn. Does nothing for a null owner or the calling thread itself. See
  // kernel/scheduling.md#lock-owners.
  class Donation {
  public:
    explicit Donation(ThreadRef owner);
    ~Donation();

    Donation(const Donation &) = delete;
    Donation &operator=(const Donation &) = delete;

  private:
    // Kept for the wait, so that the thread it names outlives Thread::owner_.
    ThreadRef owner_;
  };

  // The frame the thread last entered the kernel from ring three with, recorded by the entry
  // stubs: where its ring-three state is while it is in the kernel. Null before it first runs, when
  // prepareKernelStack's frame is the state it will start with.
  TrapFrame *userFrame() const { return userFrame_; }

  // Suspension, counted. The thread stops at its next return to ring three (or at once, if it is
  // blocked in the kernel or not yet started) and stays stopped until every suspension is resumed.
  // See kernel/exceptions.md.
  void suspend();
  void resume();

  // Recomputes whether the thread should stop, after its own or its process's suspensions changed.
  void updateStop();

  // Whether the thread is to end or stop at its next return to ring three. For the calling thread
  // when it runs something other than kernel code, which is the one thing in a call that can go on
  // for as long as it likes: a guest. Whatever sets either flag on a running thread interrupts its
  // processor afterwards, so a thread that reads this with interrupts off and then runs the guest
  // is brought back out.
  bool wantedAtReturn() const { return terminate_.load() || stop_.load(); }

  // The guest processor the thread is running, which the scheduler tells as it switches away from
  // the thread (unloadGuest), or null outside Vcpu::runGuest. Set only by the thread itself.
  Vcpu *vcpu() const { return vcpu_; }
  void setVcpu(Vcpu *vcpu) { vcpu_ = vcpu; }

  // The thread state calls (see common-include/base/system/thread.h). A thread's state is read
  // while it is stopped: suspended, held in an exception, or not yet started, and also while it is
  // suspended and blocked in a call, when its frame holds the call's arguments until it returns.
  // Writing needs it stopped where it next returns to ring three, or the calling thread itself.
  // `buffer` holds the kind's structure; the caller has checked its size.
  enum class StateResult { kDone, kNotStopped, kRefused };
  StateResult readState(desktop::ThreadStateKind kind, void *buffer);
  StateResult writeState(desktop::ThreadStateKind kind, const void *buffer);

  // threadContinue: replaces the calling thread's general state and, if given, its vector state,
  // both or neither, and keeps the system call returning from storing its result over them.
  StateResult continueWith(const desktop::ThreadGeneralState &general,
                           const desktop::ThreadVectorState *vector);

  // Counts writes to the thread's frame, so a caller can tell whether one happened while it waited.
  uint32_t frameWrites() const { return frameWrites_; }

  // Marks the thread's frame as replaced by the system call it is in, which then returns no result
  // over it; and on x86_64 makes it leave through iretq, which restores every register.
  void keepReplacedFrame() {
    fullReturn_ = true;
    keepFrame_ = true;
  }

  // Whether a single-step exception follows the thread's next instruction.
  bool singleStep() const { return singleStep_; }
  void setSingleStep(bool step) { singleStep_ = step; }

  // Called from the trap return, on the way back to ring three, when stop_ is set: waits until the
  // thread may run again or is asked to terminate, and returns either way. The caller then checks
  // for termination again.
  static void stopAtReturn(TrapFrame *frame);

  // Raises an exception on the calling thread and offers it to each stage of its process in turn.
  // Returns true if the thread should continue (a handler resumed it, or it is being terminated and
  // must reach its trap return), false if the process should end. Defined in process/exception.cpp.
  bool raiseException(desktop::ExceptionReport &report);

  // Consumed by the system call return: true if the frame was replaced by the call that is
  // returning (threadContinue, or a handler during exceptionRaise), so the result is not stored.
  bool takeKeepFrame() {
    auto keep = keepFrame_;
    keepFrame_ = false;
    return keep;
  }

  friend void asmoffsets();
  friend class Process;
  friend class Exception;
  friend void sleep(uint64_t duration, uint64_t slack);
  friend void terminateCurrentThread();
  friend class Object;

private:
  friend void waitHandoffSelfTest();
  friend void prioritySelfTest();
  Thread(uint64_t id, Process *process, ThreadFunction address, void *context, void *entryPoint,
         void *stackTop);
  void addToRunQueue();
  void prepareKernelStack();

  // Notes who is waking this thread from a wait, and when, for the switch record that next starts
  // it, when scheduling is traced: the thread making the call, or for a wake from an interrupt
  // handler or deferred call, that function. `signalled` is the type of the object the wake
  // signals. Called by the waker before the thread is queued; see library/trace.md#critical-paths.
  void noteWake(ObjectType signalled);
  int processWaitBlocks(bool abandonAll);

  // Asks another thread to terminate and pushes it toward doing so. The thread terminates itself on
  // its way back to ring three, since only it can unwind the kernel work it is in the middle of.
  void requestTerminate();

  // Handles the thread the scheduler stub just switched away from. Called from the stub right after
  // the incoming stack pointer is loaded, because every transition here hands the outgoing thread
  // to someone who will use its kernel stack (another processor resuming it, or the reaper freeing
  // it), which must not happen while this processor is still on it.
  static void completeSwitch();
  static void selectThread();

  // The fair scheduler. These access the state below, so they are members.
  //
  // eligible() says whether a thread has had no more than its share; pickFair() picks a level's
  // next thread; levelOf() is the level a thread is counted against; joinFair(), leaveFair() and
  // chargeFair() maintain a level's competitor count and virtual clock as threads arrive, block and
  // run. schedule() decides whether a queued thread should preempt a running one.
  static bool eligible(const Thread &thread);
  static Thread *pickFair(int level);
  static int levelOf(Thread &thread);
  static void joinFair(Thread &thread, int level);
  static void leaveFair(Thread &thread);
  static void chargeFair(Thread &thread, uint64_t elapsed);
  static void schedule();

  // Placement on a hybrid machine (kernel/scheduling.md#placement), under the scheduler lock.
  //
  // placementAt() is where a thread goes now, from its latency class, its level and, for a normal
  // thread, whether its utilization at `now` says it keeps a little processor busy, which it
  // records. A thread running since `runningSince` (zero if it is not running) on a processor whose
  // share is `share` counts that time as well. pickPlaced() is pickFair() for processor `self`
  // among the level's threads that suit it, preferring an eligible one placed `wanted`, or null if
  // none suits it. chargeUtilization() adds a quantum that ran from `start` to `now` on a
  // processor whose share is `share`.
  Placement placementAt(const PlacementTopology &topology, uint64_t now, uint64_t runningSince,
                        uint32_t share);
  static Thread *pickPlaced(const PlacementTopology &topology, int level, Placement wanted,
                            unsigned self, uint64_t now);
  static void chargeUtilization(Thread &thread, uint64_t start, uint64_t now, uint32_t share);

  // Moves a competing thread whose priority no longer gives the level it is counted against.
  // relevel() returns whether it moved; setProcessPriority() is Process::setPriority, here because
  // the store has to be ordered by the scheduler lock against threads joining a level.
  static bool relevel(Thread &thread);
  static void setProcessPriority(Process &process, Process::Priority priority);

  // Starving threads (kernel/scheduling.md#starving-threads), under the scheduler lock.
  //
  // longestStarving() is the user thread that has been queued longest below the normal level, or
  // null. rescueDue() is when it may next be given a slice at the normal level, or kNoDeadline;
  // rescueStarving() moves it there if that has come, and armRescue() has this processor look again
  // when it does. endRescue() puts a rescued thread back at its own level, and endSpentRescues()
  // every one that is running and has had its slice.
  static Thread *longestStarving();
  static uint64_t rescueDue();
  static void rescueStarving();
  static void armRescue();
  static void endRescue(Thread &thread);
  static void endSpentRescues();

  // The level its process's priority and its own give this thread, before anything raises it.
  uint_fast8_t ownLevel();

  // Sets boost_ from what raises this thread. Its caller moves the thread with relevel().
  void updateBoost();

  // Lock owners (kernel/scheduling.md#lock-owners), under the scheduler lock. After `thread`'s
  // level changed, counts it at its new level among what its owner's waiters give, moves the owner
  // if that changes the owner's level, and so on to the owner's own owner. Returns whether anything
  // moved between queues.
  static bool passOn(Thread &thread);

  // The slice this thread is given now: its latency class's, but no longer than a normal one while
  // it is raised above its own level, where it holds up threads it does not normally compete with.
  uint64_t currentSlice();

#ifdef DBG
  // Read under the scheduler lock for process/priority_test.cpp: a level's competitor count, and
  // the level a thread is counted against (-1 if it is not competing).
  static uint_fast32_t competitorsAt(int level);
  static int competingLevel(Thread &thread);
#endif

  // Slice expiry, deferred from the timer interrupt. A friend rather than a member because deferred
  // calls are plain function pointers.
  friend void sliceExpired(void *context);
  [[noreturn]] void terminateSelf();

  std::list<WaitBlockRef> awaiting_;

  // The thread's first argument. A kernel thread receives it from the entry trampoline; a user
  // thread finds it in the register the trap return restores.
  void *context_;

  // The ring three entry point and initial stack pointer. Null for kernel threads, which start at
  // function_.
  void *entryPoint_;

  ThreadFunction function_;
  SemaphoreRef parking_;
  uintptr_t *kernelStackBase_;
  uintptr_t *kernelStackPointer_;
  static constexpr unsigned kMKernelStackPages = 4;

  // Written under the scheduler lock; atomic because getAbsolutePriority and describe read it
  // without it.
  std::atomic<Priority> priority_;
  ProcessRef process_;

  int returnCode_;
  void *threadPointer_;
  TimerRef timer_;
  std::atomic_uint_fast64_t processorMicroseconds_ = 0;
  void *userStackTop_;
  std::atomic<uint32_t> state_;

  // Whether this thread is handling a pager request. Only accessed by the thread itself, so it
  // needs no lock or atomic.
  bool servicingPager_ = false;

  // Written only by this thread, so an increment needs no locked read-modify-write; atomic because
  // threadList reads it from others.
  std::atomic_uint_fast64_t systemCalls_ = 0;

  Vcpu *vcpu_ = nullptr;

  // Number of open memory reserve regions. Written only by this thread; read by it and by
  // interrupts or DPCs that run on top of it and allocate.
  unsigned memoryReserve_ = 0;

  // Set by requestTerminate from any processor, and checked by the trap return (in assembly) on the
  // way back to ring three, and by Object::waitMultiple, which refuses to block a thread that has
  // it. Separate from state_ so the trap return can check it without a lock.
  std::atomic<bool> terminate_;

  // Exception and suspension state; see kernel/exceptions.md.
  //
  // userFrame_ is written by the entry stubs on each entry from ring three. stop_ is read by the
  // trap return without a lock, like terminate_; the rest is under lock_ (the thread object's own
  // lock), which also orders kSignalSuspended with them.
  TrapFrame *userFrame_ = nullptr;
  std::atomic<bool> stop_ = false;
  uint32_t suspensions_ = 0;

  // Waiting in stopAtReturn.
  bool parked_ = false;

  // Seen in the kernel, blocked in a call or not yet started, while a stop was wanted. It cannot
  // reach ring three without stopping, so it counts as stopped for kSignalSuspended and reads.
  bool stoppedInKernel_ = false;

  // In raiseException, waiting for a handler.
  bool inException_ = false;

  // Never started: its state is the frame prepareKernelStack built.
  bool started_ = false;

  // On x86_64, leave through iretq on the way back to ring three; the system call return clears it.
  bool fullReturn_ = false;

  // The system call returning must not store its result; see takeKeepFrame.
  bool keepFrame_ = false;

  // Writes to the frame, so raiseException can tell whether a handler changed the state.
  uint32_t frameWrites_ = 0;

  bool singleStep_ = false;

  // The C++ runtime's exception globals for code running on this thread (the exceptions it has
  // caught and not finished with, and how many are in flight), or null before its first throw. See
  // currentExceptionGlobals.
  void *exceptionGlobals_ = nullptr;
  friend void **currentExceptionGlobals();

  // Released to wake a thread waiting in stopAtReturn.
  SemaphoreRef resume_;

  // Under lock_: sets kSignalSuspended to match the state above.
  void syncSuspendedLocked(Object::Notifications &pending);
  bool stopWanted() const;

  // Called from Object::waitMultiple when a thread with stop_ set blocks, so it counts as stopped.
  void noteStoppedInKernel();

  // Under lock_: whether readState and writeState may proceed.
  bool stateReadableLocked() const;
  bool stateWritableLocked() const;

  // Interrupts the thread if it is running on another processor, so it reaches a trap return.
  void interrupt();

  // Fair scheduler state, protected by the scheduler lock.
  //
  // Virtual runtime is the service this thread has received, measured on its level's virtual clock.
  // All threads on a level have equal weight, so a microsecond of processor time advances the
  // thread by one microsecond and the level by one microsecond divided by the number of competing
  // threads. A thread is eligible while its virtual runtime has not passed the level's virtual
  // time.
  //
  // The deadline is where the current slice ends. It is set when the thread joins a level and
  // renewed when a slice is used up; selection orders by it.
  uint64_t virtualRuntime_ = 0;
  uint64_t virtualDeadline_ = 0;
  uint64_t slice_;
  Latency latency_;

  // The level this thread is counted against, which may differ from its current priority: a
  // priority change while competing must not move it out of the level it was counted in. Kept after
  // the thread stops competing, so rejoining the same level can be distinguished from joining a new
  // one. -1 if it has never competed.
  int fairLevel_ = -1;
  bool competing_ = false;

  // The level this thread is raised to for now, or zero, which raises nothing. Written under the
  // scheduler lock, by updateBoost(); atomic because getAbsolutePriority is also read without it.
  std::atomic<uint8_t> boost_ = 0;

  // Raised to the normal level for one slice, after starving below it.
  bool rescued_ = false;

  // The thread holding the lock this one waits for, which the Donation in its wait keeps alive, and
  // the level this thread is counted at in that one's donations_. Null and -1 when it waits for
  // none.
  Thread *owner_ = nullptr;
  int donated_ = -1;

  // How many threads wait for a lock this one holds, by the level each is counted at. Counts rather
  // than a list, so that however many wait, each comes and goes at the same small cost.
  uint32_t donations_[9] = {};

  // Set while a Handoff is in force. Only this thread writes it, and only the processor running
  // this thread reads it, from schedule(), which an interrupt can reach partway through a write.
  std::atomic<bool> handingOff_ = false;

  // The wake noteWake recorded, which selectThread reports with the switch to this thread and
  // clears. Written by the waker before it queues the thread and read by selectThread under the
  // scheduler lock, which the queueing takes. wokenAt_ is zero when there is none.
  uint64_t wokenAt_ = 0;
  uint64_t waker_ = 0;

  // When the thread was last queued to run, zero once it has run, and the waits that added up to.
  uint64_t readySince_ = 0;
  std::atomic<uint64_t> delay_ = 0;
  uint64_t wakeSource_ = 0;
  uint32_t wokenSignalled_ = 0;

  // Placement's view of this thread, under the scheduler lock and kept only on a hybrid machine:
  // its utilization as of `utilizationAt_`, when it last stopped running, and whether it keeps a
  // little processor busy. See kernel/scheduling.md#placement.
  uint32_t utilization_ = 0;
  uint64_t utilizationAt_ = 0;
  bool busy_ = false;

  // Under nameLock_, a leaf lock, so threadList and objectInfo can copy it from any other thread.
  // Always terminated.
  Spinlock nameLock_{"thread name"};
  char name_[desktop::kThreadNameSize] = {};

#ifdef DBG
  // One-shot injection at wait commit, owned by this thread. False delays its scheduler IPI.
  bool (*waitCommitTestHook_)(void *) = nullptr;
  void *waitCommitTestContext_ = nullptr;
#endif
};

#ifdef DBG
// Checks which process an out-of-memory kill would end. Testing Process::largest() from user space
// would mean exhausting memory, so it is tested here. Defined in process/largest_test.cpp.
void processLargestSelfTest();

// Checks that a thread with higher priority than everything running gets a processor without
// waiting for the running thread's slice to end. It needs the critical level, which user space
// cannot reach. Defined in process/wakeup_test.cpp.
void wakeupPreemptionSelfTest();

// Checks that a level divides a processor evenly among equal threads, and serves a thread with a
// short slice promptly, on a level that holds only its own threads. Defined in
// process/fair_test.cpp.
void fairSchedulingSelfTest();

// Checks that a priority change moves a thread between levels: a queued thread raised is selected
// from its new level, a running thread lowered is preempted, and a process's threads move with it.
// Defined in process/priority_test.cpp.
void prioritySelfTest();
#endif
} // namespace desktop::kernel

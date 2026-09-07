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

  // The address space of the running process with the lowest identity above `after`, and in `id`
  // that process's identity. Null when there is none.
  //
  // What a sweep walks the live list with. A cursor rather than a ranking, so that a process is
  // swept because it is next and not because it is large -- and the same shape Process::list uses,
  // so that walking the live list from a point is one idea here rather than two.
  //
  // The address space rather than the process, because that is what the caller wants and because
  // asking a process for it afterwards is a race: a process still running when the list was read
  // can have finished tearing down by the time it is asked, and addressSpace() throws when it has.
  // Taken here under the live list's lock, where it is known to be there, and held -- so a sweep
  // part way through an address space keeps the tables it is walking.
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
  std::list<Thread *> threads_;
  std::atomic<uint32_t> threadCount_ = 0;
  std::atomic_uint_fast64_t processorMicroseconds_ = 0;
};

class Thread : public Object {
public:
  // What a handle to one of these permits. HandleTable::lookup reads it off this, so a handler that
  // resolved a thread can only check a thread's rights.
  using Rights = ThreadRights;

  ObjectType type() const override { return ObjectType::kThread; }

  enum class Priority { kIdle = -8, kLow = -3, kNormal = 0, kHigh = 3, kCritical = 8 };

  enum State {
    kWaitCommitted = 0, // Referenced in asm
    kWaiting = 1,       // Referenced in asm
    kTerminating = 2,   // Referenced in asm
    kCreating,
    kReady,
    kRunning,
    kSuspended,
    kTerminated,
    kWaitAborted,
    kWaitProcessing,
  };

  ~Thread();

  // Whether this thread is answering a pager request, which is the one thing that must not wait for
  // one.
  //
  // A system call handed a pointer into a page a pager has not supplied waits for it, the same as a
  // load from that address does -- a program that maps a file and passes part of it to a system
  // call is doing nothing the hardware would refuse. But a thread that took a pager packet off a
  // port is the thread expected to answer it, so one that waited here would be waiting for itself.
  //
  // Set where portWait hands over a pager packet and cleared where that thread next asks for one,
  // which is a pager loop's own shape. It is conservative in the one direction that is safe: a
  // thread holding a packet is refused even for a pageset that has nothing to do with it, and gets
  // the kAccess it would have got before any of this.
  bool servicingPager() const { return servicingPager_; }
  void setServicingPager(bool servicing) { servicingPager_ = servicing; }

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
  ProcessRef getProcess();

  // The same, without taking a reference. For callers that are the thread itself, or are holding it
  // some other way, and would otherwise pay two atomic operations to look at something that cannot
  // go away underneath them: a thread holds its process, so this is live for as long as the thread
  // the caller already has is.
  Process *process() const { return process_.get(); }
  State getState();
  void setPriority(Priority priority);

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
  int queuedPriority_;
  int returnCode_;
  void *threadPointer_;
  TimerRef timer_;
  std::atomic_uint_fast64_t processorMicroseconds_ = 0;
  void *userStackTop_;
  std::atomic<uint32_t> state_;

  // Whether this thread is answering a pager request. Read and written only by the thread itself,
  // so it needs neither a lock nor an atomic.
  bool servicingPager_ = false;

  // Set by requestTerminate, from any processor, and tested by the trap return in assembly on the
  // way back to ring three. A byte rather than a flag inside state_ because the two answer
  // different questions and the trap return has to be able to ask this one without a lock.
  std::atomic<bool> terminate_;
};
} // namespace desktop::kernel

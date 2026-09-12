/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Thread reaper
 *   Desktop Kernel Core Component
 **********************************************************/
#include "process_int.h"

#include <kernel/semaphore.h>

namespace desktop::kernel {

// Intrusive, so that handing a thread over allocates nothing. completeSwitch reaches here from the
// incoming thread's stack, immediately after the switch stub, and there is nothing there to unwind
// an exception to -- nor anything that has opened a memory reserve region, the incoming thread
// being whichever one the scheduler happened to pick.
//
// The list holds the reference the caller transfers. There is no ThreadRef in it to say so, which
// is what the take below is careful about.
static boost::intrusive::list<Thread, boost::intrusive::base_hook<ThreadReapHook>> DeadThreads;
static Spinlock DeadThreadsLock;
static SemaphoreRef ReaperSemaphore;

void reapThread(Thread *thread) {
  {
    Spinlock::Region lock(DeadThreadsLock);
    DeadThreads.push_back(*thread);
  }

  ReaperSemaphore->release();
}

int reaperThread(void *context) {
  for (;;) {
    // The whole loop, and not only the release below it. This thread exists to give memory back, so
    // it is the last thing that should be stopped by there being none -- and even the wait at the
    // top of the loop allocates, having a wait block to build.
    MemoryReserve::Region reserve;

    ReaperSemaphore->wait();

    ThreadRef thread;
    {
      Spinlock::Region lock(DeadThreadsLock);
      assert(!DeadThreads.empty());

      auto &dead = DeadThreads.front();
      DeadThreads.pop_front();

      // The reference the list was holding, taken over rather than added to. Raising the count and
      // lowering it again around a value that may already be the last one would destroy the thread
      // here, under this lock.
      thread = ThreadRef(&dead, false);
    }

    // Nothing here waits for the thread to finish with itself, because nothing reaches this list
    // until it has. A thread that ended itself is handed over by Thread::completeSwitch, which runs
    // on the incoming thread's stack and so is the first moment no processor is standing on the
    // outgoing one; a thread that never ran is handed over by requestTerminate, already in this
    // state. Both arrive Terminated.
    assert(thread->getState() == Thread::State::kTerminated);

    auto process = thread->getProcess();

    // Out of the process's list here rather than where the thread asked to die, because a thread
    // still has work to do between the two: it runs to the end of terminateSelf and is descheduled,
    // and the scheduler loads its process's page directory to get it there. Removing it earlier
    // would let the last thread to reach this point tear the process down while another one was
    // still on a run queue, waiting to be resumed in the address space being released.
    //
    // The reference this holds is what makes it safe: a thread found in the list always names a
    // live object, and this one is not given up until it has been taken out.
    process->removeThread(thread.get());

    // The last reference, ordinarily. ~Thread gives back the kernel stack, which is an unmap like
    // any other now that it is not the one under this stack pointer.
    thread = nullptr;

    // Asked of every process whose thread has just gone, and answered by the process itself: it is
    // teardown that decides whether this was the last one, under the lock that a thread being
    // created would take. Nothing of the process is left to run when it was, so this is where it
    // gives up its handles and its address space -- and the reaper is a thread of the system
    // process, not running in the address space it is releasing, which is why the work is here.
    process->teardown();
  }
}

void createReaper() {
  ReaperSemaphore = Semaphore::create(0, INT_MAX);

  auto reaper = Thread::create(reaperThread);

  // Above everything that can produce work for it, so that the memory a dead thread and a dead
  // process are holding comes back before whatever asked for their death runs again.
  reaper->setPriority(Thread::Priority::kHigh);
  reaper->start();
}
} // namespace desktop::kernel

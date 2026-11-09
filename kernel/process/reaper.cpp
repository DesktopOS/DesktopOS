/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Thread reaper
 *   Desktop Kernel Core Component
 **********************************************************/
#include "process_int.h"

#include <kernel/semaphore.h>

namespace desktop::kernel {

// Intrusive, so handing a thread over allocates nothing. completeSwitch reaches here on the
// incoming thread's stack right after the switch stub, where an exception has nowhere to go and no
// memory reserve region is open (the incoming thread is whichever the scheduler picked).
//
// The list holds the reference the caller transferred, with no ThreadRef to represent it, so the
// take below adopts it carefully.
static boost::intrusive::list<Thread, boost::intrusive::base_hook<ThreadReapHook>> DeadThreads;
static Spinlock DeadThreadsLock{"dead threads"};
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
    // Cover the whole loop, not just the release. This thread exists to free memory, so running out
    // must not stop it, and even the wait at the top allocates a wait block.
    MemoryReserve::Region reserve;

    ReaperSemaphore->wait();

    ThreadRef thread;
    {
      Spinlock::Region lock(DeadThreadsLock);
      assert(!DeadThreads.empty());

      auto &dead = DeadThreads.front();
      DeadThreads.pop_front();

      // Adopt the list's reference instead of adding one: incrementing and decrementing around what
      // may be the last reference would destroy the thread here, under this lock.
      thread = ThreadRef(&dead, false);
    }

    // No waiting for the thread to finish with itself: nothing reaches this list until it has. A
    // thread that ended itself is handed over by Thread::completeSwitch, which runs on the incoming
    // stack, the first moment no processor is on the outgoing one; a thread that never ran is
    // handed over by requestTerminate. Both arrive Terminated.
    assert(thread->getState() == Thread::State::kTerminated);

    auto process = thread->getProcess();

    // Removed from the process's list here rather than when the thread asked to exit, because it
    // still has work between the two: it runs to the end of terminateSelf and is descheduled, and
    // the scheduler loads its process's page directory to do that. Removing it earlier would let
    // the last thread to arrive here tear down the process while another was still on a run queue
    // in the address space being released.
    //
    // The reference held here makes this safe: every thread in the list is live, and this one is
    // only released after removal.
    process->removeThread(thread.get());

    // Normally the last reference. ~Thread frees the kernel stack, an ordinary unmap now that it is
    // not under this stack pointer.
    thread = nullptr;

    // The process decides, under the lock thread creation takes, whether this was its last thread.
    // If so, nothing of it is left running, and it releases its handles and address space here; the
    // reaper belongs to the system process, so it is not running in the address space it releases.
    process->teardown();
  }
}

void createReaper() {
  ReaperSemaphore = Semaphore::create(0, INT_MAX);

  auto reaper = Thread::create(reaperThread);

  // Above everything that can create work for it, so memory held by dead threads and processes
  // returns before whatever requested their deaths runs again.
  reaper->setPriority(Thread::Priority::kHigh);
  reaper->start();
}
} // namespace desktop::kernel

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Thread reaper
 *   Desktop Kernel Core Component
 **********************************************************/
#include "process_int.h"
#include <emmintrin.h>

#include <kernel/semaphore.h>

namespace desktop::kernel {

static std::list<ThreadRef> DeadThreads;
static Spinlock DeadThreadsLock;
static SemaphoreRef ReaperSemaphore;

void reapThread(Thread *thread) {
  {
    Lock::Region lock(DeadThreadsLock);

    // The reference the caller transferred, taken over by the list. Constructed from the pointer
    // rather than from a ThreadRef so that the count is not raised and lowered around a value that
    // may already be the last one.
    DeadThreads.push_back(ThreadRef(thread, false));
  }

  ReaperSemaphore->release();
}

int reaperThread(void *context) {
  for (;;) {
    ReaperSemaphore->wait();

    ThreadRef thread;
    {
      Lock::Region lock(DeadThreadsLock);
      assert(!DeadThreads.empty());
      thread = std::move(DeadThreads.front());
      DeadThreads.pop_front();
    }

    // The handshake with the scheduler. A thread that ended itself asked to be descheduled and is
    // still standing on its kernel stack until the scheduler has switched off it; the state changes
    // to Terminated in the interrupt handler at the instruction after the stack pointer is loaded
    // from the incoming thread. Freeing the stack before that unmaps it under a live stack pointer.
    //
    // A thread that never ran is already Terminated and does not spin here.
    while (thread->getState() != Thread::State::kTerminated) {
      _mm_pause();
    }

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

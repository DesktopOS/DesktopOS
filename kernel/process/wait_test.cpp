/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Wait handoff self test
 *   Desktop Kernel Core Component
 **********************************************************/
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/process.h>
#include <kernel/processor.h>
#include <kernel/semaphore.h>

#ifdef DBG
namespace desktop::kernel {

void waitHandoffSelfTest() {
  auto thread = Thread::current();
  auto semaphore = Semaphore::create(0, 1);

  // Deliver at dispatch level after commit, before the scheduler can take the stack away.
  thread->waitCommitTestContext_ = semaphore.get();
  thread->waitCommitTestHook_ = [](void *context) {
    if (currentThread()->getState() != Thread::State::kWaitCommitted) {
      panic("Wait signal injection did not reach a committed wait");
    }
    static_cast<Semaphore *>(context)->release();
    return true;
  };

  if (!semaphore->wait(100000) || thread->waitCommitTestHook_ || semaphore->wait(0)) {
    panic("A signal during wait commit was lost or counted twice");
  }

  // Suppress the initial kick. Only the timeout or another scheduler request can resume us.
  // Returning before that timeout exposes reliance on immediate self-IPI delivery.
  thread->waitCommitTestHook_ = [](void *) { return false; };
  auto started = getMonotonicTicks();
  constexpr uint64_t kTimeout = 2000;
  if (semaphore->wait(kTimeout) || thread->waitCommitTestHook_ ||
      (getMonotonicTicks() - started < kTimeout)) {
    panic("A committed wait returned before its timeout");
  }

  thread->waitCommitTestContext_ = nullptr;

  // A termination request that found the thread running in the kernel, before it reached a wait.
  // Nothing will signal the semaphore, so a wait that blocked here would never return. Only a
  // return to ring three acts on the flag, and this thread never makes one, so clearing it after
  // leaves the thread as it was.
  thread->terminate_.store(true);
  auto refused = !semaphore->wait();
  thread->terminate_.store(false);
  if (!refused || (thread->getState() != Thread::State::kRunning)) {
    panic("A thread asked to terminate blocked in a wait");
  }

  DbgPrintf("Wait handoff handles a committed signal, delayed scheduler delivery and a pending "
            "termination");
}

} // namespace desktop::kernel
#endif

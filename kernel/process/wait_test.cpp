/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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
  DbgPrintf("Wait handoff handles a committed signal and delayed scheduler delivery");
}

} // namespace desktop::kernel
#endif

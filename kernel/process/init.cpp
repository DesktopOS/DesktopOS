/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Scheduler
 *   Desktop Kernel Core Component
 **********************************************************/
#include "process_int.h"
#include <arch/boot.h>
#include <kernel/interrupt.h>
#include <kernel/processor.h>

namespace desktop::kernel {
void scheduleFromBoot(const char *failure) {
  invokeScheduler(-1);

  constexpr uint64_t kMostMicroseconds = 1000000;
  auto start = getMonotonicTicks();
  while (getMonotonicTicks() - start < kMostMicroseconds) {
    cpuRelax();
  }

  panic(failure);
}
} // namespace desktop::kernel

namespace desktop::kernel::boot {

void initializeProcessManager() {
  initializeInterruptObjects();

  for (int i = 0; i < countof(RunQueue); ++i) {
    RunQueue[i] = new ThreadQueue();
  }

  // Create the system process.
  Process::createSystemProcess();

  currentPcb()->idleThread =
      Thread::create(idleThread, const_cast<bool *>(&StartApData->initFinished));

  currentPcb()->idleThread->setPriority(Thread::Priority::kIdle);

  // Before anything that could exit: the reaper completes thread and process deaths, and there is
  // nowhere to hand them until it exists.
  createReaper();

  // Then the reclaim sweep. After the reaper, which returns dead processes' memory, and before
  // anything can fill a cache.
  createReclaimer();

  Thread::create(initializationThread)->start();

  // Both threads are queued and nothing is running on this processor, so the scheduler starts here.
  // The same call starts an application processor once it has an idle thread.
  scheduleFromBoot("The boot processor was never scheduled");
}
} // namespace desktop::kernel::boot

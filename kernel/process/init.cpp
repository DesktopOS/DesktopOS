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

namespace desktop::kernel::boot {

void initializeProcessManager() {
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
  // The same call starts an application processor once it has an idle thread. Does not return.
  invokeScheduler(-1);
  panic("Scheduler error");
}
} // namespace desktop::kernel::boot

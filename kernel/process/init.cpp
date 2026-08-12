/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Scheduler
 *   Desktop Kernel Core Component
 **********************************************************/
#include "process_int.h"
#include <arch/boot.h>

namespace desktop::kernel::boot {

void initializeProcessManager() {
  for (int i = 0; i < countof(RunQueue); ++i) {
    RunQueue[i] = new std::deque<Thread *>();
  }

  Object::create("/System/Processes", Object::CreateFlags::kDirectory |
                                          Object::CreateFlags::kPersistent |
                                          Object::CreateFlags::kCreateOnly);

  // Create the system process.
  Process::createSystemProcess();

  currentPcb()->idleThread =
      Thread::create(idleThread, const_cast<bool *>(&StartApData->initFinished));

  currentPcb()->idleThread->setPriority(Thread::Priority::kIdle);

  // Before anything that could die. The reaper is what finishes a thread's death and a process's,
  // and there is nowhere to hand either of them until it exists.
  createReaper();

  Thread::create(initializationThread)->start();

  // Both threads are queued and nothing is running on this processor, so this is where the
  // scheduler begins. The same call is what starts an application processor once it has an idle
  // thread. There is no return from it.
  invokeScheduler(-1);
  panic("Scheduler error");
}
} // namespace desktop::kernel::boot

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Scheduler
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/process.h>

namespace desktop::kernel::boot {

void initializeProcessManager() {
  for (int i = 0; i < countof(RunQueue); ++i) {
    RunQueue[i] = new std::deque<Thread *>();
  }

  Object::create("/System/Processes", Object::CreateFlags::kDirectory |
                                          Object::CreateFlags::kPersistent |
                                          Object::CreateFlags::kCreateOnly);

  //
  // Create the system process.
  //
  Process::createSystemProcess();

  currentPcb()->idleThread =
      Thread::create(idleThread, const_cast<bool *>(&StartApData->initFinished));

  currentPcb()->idleThread->setPriority(Thread::Priority::kIdle);
  auto initThread = Thread::create(initializationThread);

  //
  // Start the system initialization thread. There is no return from this function.
  //
  initThread->start();
  panic("Scheduler error");
}
} // namespace desktop::kernel::boot

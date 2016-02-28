/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Scheduler
*   Muon Kernel Core Component
**********************************************************/
#include <private/process.h>

namespace Muon::Kernel::Boot {

void InitializeProcessManager()
{
    for (int i = 0; i < countof(RunQueue); ++i)
    {
        RunQueue[i] = new std::deque<Thread *>();
    }

    //
    // Create the system process.
    //
    Process::Create("");

    CurrentPcb()->IdleThread = Thread::Create(IdleThread);
    CurrentPcb()->IdleThread->SetPriority(Thread::Priority::Idle);
    Thread::Create(InitializationThread);

    CurrentPcb()->SchedulerDpc.Queue();
}
}

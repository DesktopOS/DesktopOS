/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Scheduler
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/process.h>

namespace Desktop::Kernel::Boot
{

    void InitializeProcessManager()
    {
        for (int i = 0; i < countof(RunQueue); ++i)
        {
            RunQueue[i] = new std::deque<Thread *>();
        }

        Object::Create(
            "/System/Processes",
            Object::CreateFlags::Directory | Object::CreateFlags::Persistent | Object::CreateFlags::CreateOnly);

        //
        // Create the system process.
        //
        Process::Create("");

        CurrentPcb()->IdleThread = Thread::Create(IdleThread,
                                                  const_cast<bool *>(&StartApData->InitFinished));

        CurrentPcb()->IdleThread->SetPriority(Thread::Priority::Idle);
        auto initThread = Thread::Create(InitializationThread);

        //
        // Start the system initialization thread. There is no return from this function.
        //
        initThread->Start();
        Panic("Scheduler error");
    }
}

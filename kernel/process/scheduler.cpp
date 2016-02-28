/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Scheduler
*   Muon Kernel Core Component
**********************************************************/
#include <private/process.h>

namespace Muon::Kernel {

std::deque<Thread *> *RunQueue[MaxPriority];


int IdleThread(void *context)
{
    for (;;)
    {
        asm volatile("hlt");
    }
}
}

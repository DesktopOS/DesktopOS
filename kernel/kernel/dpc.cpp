/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Deferred procedure call support
*   Muon Kernel Core Component
**********************************************************/
#include <private/kernel.h>

namespace Muon::Kernel {


Dpc::Dpc(DpcFunction function, void *context)
    : m_context(context), m_function(function)
{
}


void Dpc::Handler(TrapFrame *frame)
{
    //Breakpoint();
    auto &DpcLock = CurrentPcb()->DpcLock;
    auto &DpcQueue = CurrentPcb()->DpcQueue;

    DpcLock.Acquire();
    while (!DpcQueue.empty())
    {
        auto &dpc = DpcQueue.front();
        DpcQueue.pop_front();
        DpcLock.Release();
        dpc.m_function(frame, dpc.m_context);
        DpcLock.Acquire();
    }

    DpcLock.Release();
}


void Dpc::Queue()
{
    //Breakpoint();
    Lock::Region lock(CurrentPcb()->DpcLock);
    CurrentPcb()->DpcQueue.push_front(*this);
    WriteIcr(IcrMode::Self, 0x20);
}
}

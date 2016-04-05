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
    auto &DpcLock = CurrentPcb()->DpcLock;
    auto &DpcQueue = CurrentPcb()->DpcQueue;

    DpcLock.Acquire();
    while (!DpcQueue.empty())
    {
        auto &dpc = DpcQueue.front();
        DpcQueue.pop_front();
        DpcLock.Release();
        dpc.m_function(dpc.m_context);
        DpcLock.Acquire();
    }

    DpcLock.Release();
}


void Dpc::Queue(int number)
{
    if (number == -1)
    {
        number = CurrentPcb()->Number;
    }

    Lock::Region lock(Pcb(number)->DpcLock);
    Pcb(number)->DpcQueue.push_front(*this);
    SendIpi(DpcVector, Pcb(number)->ApicId);
}
}

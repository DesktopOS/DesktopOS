/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Deferred procedure call support
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/kernel.h>

namespace Desktop::Kernel
{

    Dpc::Dpc(DpcFunction function, void *context)
        : m_context(context), m_function(function), m_lock(Irql::High)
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
            {
                Lock::Region lock(dpc.m_lock);
                DpcQueue.pop_front();
            }

            DpcLock.Release();
            dpc.m_function(dpc.m_context);
            DpcLock.Acquire();
        }

        DpcLock.Release();
    }

    bool Dpc::Queue(int number)
    {
        Lock::Region queueLock(Pcb(number)->DpcLock);
        Lock::Region dpcLock(m_lock);

        if (is_linked())
        {
            return false;
        }

        Pcb(number)->DpcQueue.push_front(*this);
        SendIpi(DpcVector, Pcb(number)->ApicId);
        return true;
    }
}

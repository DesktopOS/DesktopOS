/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Time support
*   Muon Kernel Core Component
**********************************************************/
#include <private/kernel.h>

namespace Muon::Kernel {


static std::atomic<uint64_t> NextDueTime(-1);
uint64_t RealtimeClockOffset;
MaxTimerQueue *TimerQueueMax;
MinTimerQueue *TimerQueueMin;
Spinlock TimerQueueLock(Irql::Timer);
uint64_t TscCyclesInOneMicrosecond;


bool CompareTimersMax(const Timer *lhs, const Timer *rhs)
{
    return lhs->GetMaxExpiration() < rhs->GetMaxExpiration();
}


bool CompareTimersMin(const Timer *lhs, const Timer *rhs)
{
    return lhs->GetMinExpiration() < rhs->GetMinExpiration();
}


void ProcessTimers(void *context)
{
    assert(CurrentPcb()->Number == 0);

    auto now = GetMonotonicTicks();

    TimerQueueLock.Acquire();
    while (!TimerQueueMin->empty())
    {
        auto timer = TimerQueueMin->top();

        //
        // Stop processing timers once the minimum expiration time is beyond the current time. Set
        // a CPU timer for the earlier max expiration time.
        //
        if (timer->GetMinExpiration() > now)
        {
            DbgPrintf("Setting max expiration");
            RequestTimer((*(TimerQueueMax->begin()))->GetMaxExpiration());
            return;
        }

        TimerQueueMin->pop();
        TimerQueueMax->erase(timer);
        TimerQueueLock.Release();

        //
        // Signal the timer, thereby awakening all waiters.
        //
        timer->Signal();

        //
        // Reset the timer to its initial state and release the reference that was taken when the
        // timer was added to the queue. This is safe to do outside the timer queue lock since a Set
        // call will only succeed once these values are both cleared.
        //
        timer->m_maxExpiration = 0;
        timer->m_minExpiration = 0;
        timer->Close();

        TimerQueueLock.Acquire();
    }
    TimerQueueLock.Release();
}


static void SetTimer(void *context)
{
    assert(CurrentPcb()->Number == 0);

    auto next = NextDueTime.load();
    auto now = GetMonotonicTicks();

    if (next < now)
    {
        //
        // If the timer is due in the past, set the APIC timer to fire immediately.
        //
        SetApicTimer(0);
    }
    else
    {
        //
        // SetApicTimer operates on a millisecond granularity.
        //
        SetApicTimer((next - now + 999) / 1000);
    }
}


static Dpc ProcessTimersDpc(ProcessTimers);
static Dpc SetTimerDpc(SetTimer);


uint64_t GetMonotonicTicks()
{
    return __rdtsc() / TscCyclesInOneMicrosecond;
}


uint64_t GetRealtimeClock()
{
    return GetMonotonicTicks() + RealtimeClockOffset;
}


void RequestTimer(uint64_t microseconds)
{
    DbgPrintf("RequestTimer for %lu (now %lu)", microseconds, GetMonotonicTicks());
    for (;;)
    {
        auto current = NextDueTime.load();

        //
        // If the timer is already set to fire before the desired time, there is no action needed.
        //
        if (current <= microseconds)
        {
            DbgPrintf("Early return: current %lu, new %lu", current, microseconds);
            return;
        }

        //
        // Attempt to update the next due time.
        //
        if (!NextDueTime.compare_exchange_weak(current, microseconds))
        {
            _mm_pause();
            continue;
        }

        //
        // Set the timer on the BSP.
        //
        SetTimerDpc.Queue(0);
        return;
    }
}


void Sleep(uint64_t minTime, uint64_t maxTime)
{
    auto timer = CurrentPcb()->CurrentThread->m_timer;
    timer->Set(Timer::Type::Relative, minTime, maxTime);
    timer->Wait();
}


void Stall(uint64_t microseconds)
{
    auto start = GetMonotonicTicks();
    while ((GetMonotonicTicks() - start) < microseconds)
    {
        _mm_pause();
    }
}


void TimerHandler(TrapFrame *frame)
{
    assert(CurrentPcb()->Number == 0);

    auto now = GetMonotonicTicks();

    //
    // If the next due time is now or in the past, this handler will process all events up to the
    // present time, and the next due time is reset to infinity. Otherwise, set the APIC timer again
    // in case we woke early (i.e. the APIC timer ran fast).
    //
    if (NextDueTime <= now)
    {
        NextDueTime = -1;
    }
    else
    {
        SetTimer(nullptr);
    }

    //
    // Update the quantum counters for each processor. The quantum may be updated while this handler
    // is in progress.
    //
    for (auto pcb = Processors->begin(); pcb != Processors->end(); ++pcb)
    {
        UpdateQuantum(*pcb);
    }

    //
    // Process expired timers.
    //
    ProcessTimersDpc.Queue();
}


void UpdateQuantum(ProcessorControlBlock *pcb)
{
    //
    // The quantum may be updated while this handler is in progress.
    //
    auto lastTick = pcb->LastQuantumTick.load();
    auto now = GetMonotonicTicks();
    auto quantum = pcb->Quantum.load();

    if (now < lastTick)
    {
        return;
    }

    if (!pcb->Quantum.compare_exchange_strong(quantum, quantum + now - lastTick))
    {
        return;
    }

    pcb->LastQuantumTick.compare_exchange_strong(lastTick, now);
}
}

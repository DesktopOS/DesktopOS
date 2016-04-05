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
std::priority_queue<Timer *, std::deque<Timer *>, decltype(&CompareTimers)> *TimerQueue;
Spinlock TimerQueueLock(Irql::Timer);
uint64_t TscCyclesInOneMicrosecond;


bool CompareTimers(const Timer *lhs, const Timer *rhs)
{
    return lhs->GetMinExpiration() < rhs->GetMinExpiration();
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
        SetApicTimer((next - now) / 1000);
    }
}


static Dpc ProcessTimersDpc(Timer::Process);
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
            return;
        }

        //
        // Attempt to update the next due time.
        //
        if (!NextDueTime.compare_exchange_weak(current,
                                               microseconds,
                                               std::memory_order_acquire,
                                               std::memory_order_relaxed))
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
    if (!maxTime)
    {
        maxTime = minTime;
    }

    Timer::Create(Timer::Type::Relative, minTime, maxTime)->Wait();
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
    // present time, and the next due time is reset to infinity. Otherwise, leave the next due time
    // alone.
    //
    if (NextDueTime <= now)
    {
        NextDueTime = -1;
    }

    //
    // Update the quantum counters for each processor.
    //
    for (auto pcb = Processors->begin(); pcb != Processors->end(); ++pcb)
    {
        (*pcb)->Quantum += now - (*pcb)->LastQuantumTick;
        (*pcb)->LastQuantumTick = now;
    }

    //
    // Process expired timers.
    //
    ProcessTimersDpc.Queue();
}
}

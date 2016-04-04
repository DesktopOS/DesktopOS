/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Time support
*   Muon Kernel Core Component
**********************************************************/
#include <private/kernel.h>

namespace Muon::Kernel {

uint64_t RealtimeClockOffset;
uint64_t TscCyclesInOneMicrosecond;


uint64_t GetMonotonicTicks()
{
    return __rdtsc() / TscCyclesInOneMicrosecond;
}


uint64_t GetRealtimeClock()
{
    return GetMonotonicTicks() + RealtimeClockOffset;
}


void Sleep(uint64_t minTime, uint64_t maxTime)
{
    Timer::Create(Timer::Type::Relative, minTime, maxTime)->Wait();
}


void TimerHandler(TrapFrame *frame)
{
}
}

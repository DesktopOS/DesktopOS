/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Timekeeping
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <cstdint>

// What the CMOS clock read at boot, and how the TSC relates to wall time. getRealtimeClock() is
// declared with the rest of the processor's services, in <kernel/processor.h>; these are the state
// arch/x86_64/time.cpp answers it from.
namespace desktop::kernel {
extern uint64_t RealtimeClockOffset;
extern uint64_t TscCyclesInOneMicrosecond;

// The earliest time this processor's comparator must fire, or kNoDeadline. What the idle loop
// measures a coming idle period against.
uint64_t nextLocalDeadline();
} // namespace desktop::kernel

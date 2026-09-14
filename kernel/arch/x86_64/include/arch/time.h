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

// Microseconds between heartbeat lines from the bootstrap processor's timer, or zero for none. Set
// from `heartbeat=` on the boot command line; see library/commandline.md.
extern uint64_t HeartbeatInterval;
} // namespace desktop::kernel

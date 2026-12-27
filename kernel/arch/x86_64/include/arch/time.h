/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Timekeeping
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <atomic>
#include <cstdint>
#include <kernel/counter_rate.h>
#include <x86intrin.h>

// What the CMOS clock read at boot, and how the TSC relates to wall time. getRealtimeClock() is
// declared with the rest of the processor's services, in <kernel/processor.h>; these are the state
// arch/x86_64/time.cpp answers it from.
namespace desktop::kernel {
// Atomic because clockSet replaces it while other processors read it.
extern std::atomic<uint64_t> RealtimeClockOffset;

// The time stamp counter's rate, unknown until it is calibrated.
extern CounterRate TscRate;

// The time stamp counter, once everything before has been done. rdtsc could be answered before the
// loads that precede it, and so give a time earlier than one another processor had already stored.
// Every processor of the x86-64-v3 baseline has rdtscp.
inline uint64_t readTimeStampCounter() {
  unsigned processor = 0;
  return __rdtscp(&processor);
}

// Makes the monotonic clock read `microseconds` now and advance from there. Waking from suspend
// restarts the timestamp counter, and the clock carries on from the reading taken before it
// stopped, so time asleep is not counted and no timer fires early for it. Only called while every
// other processor is stopped.
void resumeMonotonicClock(uint64_t microseconds);

// What to add to this processor's timestamp counter for a count that carries on across a suspend,
// as the monotonic clock does: getMonotonicTicks() is that count at TscRate. Changes only in
// resumeMonotonicClock. What a guest's counter is kept by; see kernel/guests.md#time.
uint64_t monotonicCycleOffset();

// Finds whether this processor counts its cycles and, on the boot processor, whether the processors
// choose their own frequency (Intel's HWP), which it then turns on for each. Called once per
// processor as it starts. See arch/x86_64/performance.cpp.
void initializePerformance();

// Writes this processor's chosen performance state, or its HWP request, to the hardware again,
// after waking from suspend returned it to firmware's choice. Nothing on a processor without
// either.
void resumePerformanceState();

// Finds this processor's energy counters, and on the boot processor whether there are any. Called
// once per processor as it starts. See arch/x86_64/energy.cpp.
void initializeEnergyCounters();

// Starts every energy counter's count again from its next reading, after waking from suspend, which
// can reset them. Only called while every other processor is stopped.
void resumeEnergyCounters();

// The energy counters' part of the timer interrupt: reads them if a reading is due, and returns
// when they next need one while the processor stays busy, or kNoDeadline. See
// arch/x86_64/energy.cpp.
uint64_t energyTimer(uint64_t now);

// The frequency governor's part of the timer interrupt: judges the window if its look is due, and
// returns when it next wants to look, or kNoDeadline. See arch/x86_64/performance.cpp.
uint64_t performanceTimer(uint64_t now);
} // namespace desktop::kernel

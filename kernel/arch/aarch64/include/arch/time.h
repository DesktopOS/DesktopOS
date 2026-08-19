/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Timekeeping
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <cstdint>
#include <kernel/processor.h>

// What wall time read at boot, and how the counter relates to microseconds. getRealtimeClock() is
// declared with the rest of the processor's services, in <kernel/processor.h>; these are the state
// arch/aarch64/time.cpp answers it from.
//
// Unlike the x86-64 port there is nothing to calibrate: CNTFRQ_EL0 states the counter's frequency,
// so the only reason to keep the divisor is to avoid dividing by a register read every time.
namespace desktop::kernel {
extern uint64_t RealtimeClockOffset;
extern uint64_t CounterTicksInOneMicrosecond;

// Starts the generic timer on the interrupt the board's devicetree gave for it, which is what makes
// this the only piece of timekeeping the machine layer has to supply.
void initializeTimer(unsigned interrupt);

// The half of it that belongs to one processor, which every processor the kernel starts has to do
// for itself.
void initializeProcessorTimer();

// Arms the timer for a single deadline, and how many times it has fired. Both exist so that boot
// can show the interrupt arriving before there is a scheduler to do anything with it.
void requestTimerTicks(uint64_t microseconds);
uint64_t timerTickCount();
} // namespace desktop::kernel

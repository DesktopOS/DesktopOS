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
#include <kernel/processor.h>

// Boot-time wall clock and the counter-to-microseconds conversion, used by arch/aarch64/time.cpp to
// implement getRealtimeClock() (declared in <kernel/processor.h>).
//
// Unlike x86-64 there is nothing to calibrate: CNTFRQ_EL0 gives the frequency, and the divisor is
// only kept to avoid reading the register for every division.
namespace desktop::kernel {
// Atomic because clockSet replaces it while other processors read it.
extern std::atomic<uint64_t> RealtimeClockOffset;
extern uint64_t CounterTicksInOneMicrosecond;

// Starts the generic timer on the interrupt the devicetree specifies: the physical timer's if
// `physical`, else the virtual timer's. The only timekeeping the machine layer supplies.
void initializeTimer(unsigned interrupt, bool physical);

// The per-processor part, which each processor the kernel starts performs itself.
void initializeProcessorTimer();

// Timer interrupt count, to show the interrupt arrives.
uint64_t timerTickCount();
} // namespace desktop::kernel

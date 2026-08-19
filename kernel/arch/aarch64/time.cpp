/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Timekeeping
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/context.h>
#include <arch/gic.h>
#include <arch/time.h>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/processor.h>

// The ARM generic timer, which is a good deal less work than the x86-64 counterpart: CNTFRQ_EL0
// states the frequency rather than leaving it to be measured against another clock, CNTPCT_EL0 is
// the count, and CNTP_TVAL_EL0 with CNTP_CTL_EL0 arm a one-shot.
//
// The EL1 physical timer rather than the virtual one. Both work on this board -- CNTVOFF_EL2 is
// zero, so the two counters agree -- but the physical timer is the one an EL1 kernel on hardware
// owns, and start.S has already asked EL2 for access to it on the path where there is an EL2.

namespace desktop::kernel {

uint64_t RealtimeClockOffset;
uint64_t CounterTicksInOneMicrosecond;

namespace {
constexpr uint64_t kTimerEnable = 1 << 0;
constexpr uint64_t kTimerMask = 1 << 1;

unsigned TimerInterrupt;

// Counted rather than acted on. Everything the interrupt is for -- expiring timers, preempting a
// thread whose quantum is up -- is the scheduler's, and there is not one yet.
volatile uint64_t TimerTicks;

uint64_t readCounter() {
  uint64_t count;

  // isb because the counter read is not ordered against anything by itself: without it the read can
  // be satisfied from before a preceding store, which is exactly the kind of thing a spin loop
  // measuring elapsed time notices.
  asm volatile("isb\n"
               "mrs %0, cntpct_el0"
               : "=r"(count));

  return count;
}

// Arms the timer to fire `ticks` from now, by counting down.
void setTimerTicks(uint64_t ticks) {
  asm volatile("msr cntp_tval_el0, %0" ::"r"(ticks));
  asm volatile("msr cntp_ctl_el0, %0" ::"r"(kTimerEnable));
}

bool timerIsr(void *) {
  ++TimerTicks;

  // Disarm, because the interrupt stays asserted for as long as the condition holds and this timer
  // is a one-shot with nothing to re-arm it yet.
  asm volatile("msr cntp_ctl_el0, %0" ::"r"(kTimerMask));
  return true;
}
} // namespace

uint64_t getMonotonicTicks() { return readCounter() / CounterTicksInOneMicrosecond; }

uint64_t getRealtimeClock() { return getMonotonicTicks() + RealtimeClockOffset; }

void stall(uint64_t microseconds) {
  auto start = getMonotonicTicks();
  while ((getMonotonicTicks() - start) < microseconds) {
    cpuRelax();
  }
}

void initializeTimer(unsigned interrupt) {
  uint64_t frequency;
  asm volatile("mrs %0, cntfrq_el0" : "=r"(frequency));

  if (!frequency) {
    panic("The generic timer does not state its frequency");
  }

  CounterTicksInOneMicrosecond = frequency / 1000000;
  if (!CounterTicksInOneMicrosecond) {
    panic("The generic timer is too slow to measure microseconds");
  }

  TimerInterrupt = interrupt;

  // Masked until something asks for a deadline. The condition is armed with the count, and leaving
  // it enabled with nothing to fire for would only assert the line.
  asm volatile("msr cntp_ctl_el0, %0" ::"r"(kTimerMask));

  installInterruptHandler(interrupt, timerIsr, nullptr);
  enableInterrupt(interrupt, Irql::kTimer);

  DbgPrintf("Generic timer at %llu Hz on interrupt %u", frequency, interrupt);
}

// How many times the timer has fired. Exists so that boot can prove the interrupt arrives before
// there is a scheduler to notice it.
uint64_t timerTickCount() { return TimerTicks; }

void requestTimerTicks(uint64_t microseconds) {
  setTimerTicks(microseconds * CounterTicksInOneMicrosecond);
}

void requestTimer(uint64_t microseconds) {
  panic("The timer queue needs a scheduler, which is not implemented on aarch64");
}

void sleep(uint64_t minTime, uint64_t maxTime) {
  panic("Sleeping needs a scheduler, which is not implemented on aarch64");
}
} // namespace desktop::kernel

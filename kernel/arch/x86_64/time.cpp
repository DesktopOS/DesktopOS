/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Time support
 *   Desktop Kernel Core Component
 **********************************************************/
#include <algorithm>
#include <arch/apic.h>
#include <arch/context.h>
#include <arch/time.h>
#include <cstdio>
#include <kernel/clockpage.h>
#include <kernel/debug.h>
#include <kernel/energy.h>
#include <kernel/kernel.h>
#include <kernel/lockup.h>
#include <kernel/process.h>
#include <kernel/processor.h>
#include <kernel/sampling.h>
#include <kernel/timer.h>
#include <x86intrin.h>

namespace desktop::kernel {

std::atomic<uint64_t> RealtimeClockOffset;
CounterRate TscRate;

// Programs this processor's comparator for nextLocalDeadline(), or stops it if there is nothing to
// wait for. An initial count of zero stops the timer rather than firing it, so "nothing pending"
// must be handled explicitly.
//
// The caller is already at timer level. Everything that arms the timer reads the deadlines it arms
// from, and the handler doing so mid-way would arm for a deadline about to be overwritten.
static void armLocalTimerAtTimerLevel() {
  assert(getIrql() >= Irql::kTimer);

  auto deadline = nextLocalDeadline();

  if (deadline == kNoDeadline) {
    stopApicTimer();
    return;
  }

  auto now = getMonotonicTicks();

  // A deadline in the past asks for the soonest possible interrupt, not none.
  setApicTimer((deadline < now) ? 0 : (deadline - now));
}

// Added to the counter's reading, in its counts, so the clock carries on from where it stopped
// across a suspend, whose wake restarts the counter. Only changed while every other processor is
// stopped; see resumeMonotonicClock.
static uint64_t CounterOffset;

uint64_t getMonotonicTicks() {
  return TscRate.microseconds(readTimeStampCounter() + CounterOffset);
}

void resumeMonotonicClock(uint64_t microseconds) {
  // Unsigned arithmetic wraps, so this is also right if the counter kept running through the sleep
  // and now reads ahead of `microseconds`.
  CounterOffset = TscRate.counts(microseconds) - readTimeStampCounter();
  clockPageChanged();
}

uint64_t monotonicCycleOffset() { return CounterOffset; }

void rearmLocalTimer() {
  InterruptProtection::Region protection(std::max(getIrql(), Irql::kTimer));
  armLocalTimerAtTimerLevel();
}

uint64_t getRealtimeClock() {
  return getMonotonicTicks() + RealtimeClockOffset.load(std::memory_order_relaxed);
}

void setRealtimeClock(uint64_t microseconds) {
  RealtimeClockOffset.store(microseconds - getMonotonicTicks(), std::memory_order_relaxed);
  clockPageChanged();
}

void clockFigures(ClockPage &into) {
  // rdtscp runs in user mode, since CR4.TSD is never set.
  into.source = static_cast<uint32_t>(ClockSource::kTimeStampCounter);
  into.frequency = TscRate.hertz();
  into.multiplier = TscRate.multiplier();
  into.counterOffset = CounterOffset;
  into.realtimeOffset = RealtimeClockOffset.load(std::memory_order_relaxed);
}

void requestPreemption(uint64_t microseconds) {
  // At timer level throughout, so the handler cannot run between lowering the deadline and arming
  // for it and leave the timer armed for the replaced deadline. Or above it, for a caller arming
  // from an IPI.
  InterruptProtection::Region protection(std::max(getIrql(), Irql::kTimer));

  auto &deadline = currentPcb()->schedulerDeadline;

  // This processor's own field, so only this processor's timer handler could race, and the level
  // above excludes it. A plain compare and store suffices.
  if (microseconds < deadline.load()) {
    deadline.store(microseconds);
  }

  armLocalTimerAtTimerLevel();
}

void withdrawPreemption(uint64_t microseconds) {
  InterruptProtection::Region protection(std::max(getIrql(), Irql::kTimer));

  auto &deadline = currentPcb()->schedulerDeadline;
  if (deadline.load() == microseconds) {
    deadline.store(kNoDeadline);
    armLocalTimerAtTimerLevel();
  }
}

void stall(uint64_t microseconds) {
  auto start = getMonotonicTicks();
  while ((getMonotonicTicks() - start) < microseconds) {
    _mm_pause();
  }
}

// Each processor arms its own comparator, so this arrives on the processor that asked: for its
// scheduling deadline, or for its promise to look at the machine's timer queue.
void timerHandler(TrapFrame *frame) {
  auto now = getMonotonicTicks();

  // Clear an expired scheduling deadline before calling the scheduler, which picks what runs next
  // and requests a new deadline for it. Left in place, it would keep the armed time in the past and
  // bring this handler straight back.
  //
  // A deadline still in the future means the comparator fired slightly early (the count is scaled),
  // so it is kept and arming below requests the remainder.
  auto &deadline = currentPcb()->schedulerDeadline;
  if (deadline.load() <= now) {
    deadline.store(kNoDeadline);
  }

  // The frequency governor looks again while the processor stays busy, and the energy counters are
  // read again, which a processor that never goes idle would otherwise not do. So does the sampling
  // profiler, which records what this interrupted, the lockup watchdog, which checks the level it
  // ran at, placement, which looks at whether a little processor's thread keeps it busy, and the
  // scheduler's look for starving threads.
  auto governor = std::min({performanceTimer(now), energyTimer(now), samplingTimer(*frame, now),
                            lockupTimer(static_cast<Irql>(frame->previousIrql), frame, now),
                            placementTimer(now), rescueTimer(now)});
  if (governor < deadline.load()) {
    deadline.store(governor);
  }

  // Likewise for the timer queue: a promise that has come due is taken over by the look this
  // queues, and one still in the future means the comparator fired early and arming requests the
  // remainder.
  timerQueueInterrupt(now);

  armLocalTimerAtTimerLevel();

  // The other reason to set a timer. Expired quanta are only preempted here; every other path into
  // the scheduler is a thread becoming ready.
  reschedule();
}
} // namespace desktop::kernel

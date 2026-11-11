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

static std::atomic<uint64_t> NextDueTime(-1);
std::atomic<uint64_t> RealtimeClockOffset;
// Boost's empty intrusive sets allocate nothing, but their constructors are not declared noexcept.
MaxTimerQueue TimerQueueMax; // NOLINT(bugprone-throwing-static-initialization)
MinTimerQueue TimerQueueMin; // NOLINT(bugprone-throwing-static-initialization)
Spinlock TimerQueueLock("timer queue", Irql::kTimer);
uint64_t TscCyclesInOneMicrosecond;

void processTimers(void *context) {
  assert(currentPcb()->number == 0);

  auto now = getMonotonicTicks();

  auto previous = TimerQueueLock.acquire();
  while (!TimerQueueMin.empty()) {
    auto *timer = &*TimerQueueMin.begin();

    // Stop once the earliest minimum expiration is in the future, and request a deadline at the
    // earliest maximum instead.
    //
    // The expiration is read before releasing the lock, and the lock is released before requesting
    // the timer: requestTimer queues a DPC, which is more than a queue lock held at timer level
    // should cover.
    if (timer->getMinExpiration() > now) {
      auto expiration = TimerQueueMax.begin()->getMaxExpiration();
      TimerQueueLock.release(previous);
      requestTimer(expiration);
      return;
    }

    auto generation = timer->takeExpired();
    TimerQueueLock.release(previous);

    // Signal the timer, thereby awakening all waiters, unless it was set again or cancelled since.
    timer->expire(generation);

    // Release the reference taken when the timer was added to the queue.
    timer->close();

    previous = TimerQueueLock.acquire();
  }
  TimerQueueLock.release(previous);
}

// The earliest time this processor must be interrupted: its own scheduling deadline, plus the
// machine's timer queue on the boot processor. processTimers services one global queue on one
// processor, so other processors do not arm for it.
uint64_t nextLocalDeadline() {
  auto deadline = uint64_t{currentPcb()->schedulerDeadline.load()};

  if (currentPcb()->number == 0) {
    deadline = std::min(deadline, NextDueTime.load());
  }

  return deadline;
}

// Programs this processor's comparator for localDeadline(), or stops it if there is nothing to wait
// for. An initial count of zero stops the timer rather than firing it, so "nothing pending" must be
// handled explicitly.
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

static void setTimer(void *context) {
  assert(currentPcb()->number == 0);

  InterruptProtection::Region protection(Irql::kTimer);
  armLocalTimerAtTimerLevel();
}

static Dpc ProcessTimersDpc(processTimers);
static Dpc SetTimerDpc(setTimer);

// Added to the counter's reading so the clock carries on from where it stopped across a suspend,
// whose wake restarts the counter. Only changed while every other processor is stopped; see
// resumeMonotonicClock.
static uint64_t MonotonicOffset;

uint64_t getMonotonicTicks() { return (__rdtsc() / TscCyclesInOneMicrosecond) + MonotonicOffset; }

void resumeMonotonicClock(uint64_t microseconds) {
  // Unsigned arithmetic wraps, so this is also right if the counter kept running through the sleep
  // and now reads ahead of `microseconds`.
  MonotonicOffset = microseconds - (__rdtsc() / TscCyclesInOneMicrosecond);
  clockPageChanged();
}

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
  // rdtsc runs in user mode, since CR4.TSD is never set.
  into.source = static_cast<uint32_t>(ClockSource::kTimeStampCounter);
  into.ticksPerMicrosecond = TscCyclesInOneMicrosecond;
  into.monotonicOffset = MonotonicOffset;
  into.realtimeOffset = RealtimeClockOffset.load(std::memory_order_relaxed);
}

void requestTimer(uint64_t microseconds) {
  for (;;) {
    auto current = NextDueTime.load();

    // If the timer is already set to fire before the desired time, there is no action needed.
    if (current <= microseconds) {
      return;
    }

    // Attempt to update the next due time.
    if (!NextDueTime.compare_exchange_weak(current, microseconds)) {
      _mm_pause();
      continue;
    }

    // Queue the DPC on the BSP, which services the queue.
    SetTimerDpc.queue(0);
    return;
  }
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

void sleep(uint64_t minTime, uint64_t maxTime) {
  auto timer = currentThread()->timer_;
  timer->set(Timer::Type::kRelative, minTime, maxTime);
  timer->wait();

  // The wait can end without the timer firing, since a thread asked to terminate is removed from
  // it. Left armed, it would interfere with the thread's next wait.
  timer->cancel();
}

void stall(uint64_t microseconds) {
  auto start = getMonotonicTicks();
  while ((getMonotonicTicks() - start) < microseconds) {
    _mm_pause();
  }
}

// Each processor arms its own comparator, so this arrives on the processor that asked. Only the
// boot processor services the machine's timer queue; the others only have their scheduling
// deadline.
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
  // profiler, which records what this interrupted, and the lockup watchdog, which checks the level
  // it ran at.
  auto governor = std::min({performanceTimer(now), energyTimer(now), samplingTimer(*frame, now),
                            lockupTimer(static_cast<Irql>(frame->previousIrql), frame, now)});
  if (governor < deadline.load()) {
    deadline.store(governor);
  }

  if (currentPcb()->number == 0) {
    // Likewise for the timer queue: if expired, the DPC below takes it over; if not, this was an
    // early wake and arming requests the remainder.
    if (NextDueTime <= now) {
      NextDueTime = -1;
    }

    ProcessTimersDpc.queue();
  }

  armLocalTimerAtTimerLevel();

  // The other reason to set a timer. Expired quanta are only preempted here; every other path into
  // the scheduler is a thread becoming ready.
  reschedule();
}
} // namespace desktop::kernel

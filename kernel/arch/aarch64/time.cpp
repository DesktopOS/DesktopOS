/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Timekeeping
 *   Desktop Kernel Core Component
 **********************************************************/
#include <algorithm>
#include <arch/context.h>
#include <arch/gic.h>
#include <arch/time.h>
#include <atomic>
#include <kernel/clockpage.h>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/lockup.h>
#include <kernel/process.h>
#include <kernel/processor.h>
#include <kernel/sampling.h>
#include <kernel/timer.h>

// The ARM generic timer. Simpler than x86-64: CNTFRQ_EL0 gives the frequency instead of it having
// to be measured, CNTVCT_EL0 is the count, and CNTV_TVAL_EL0 with CNTV_CTL_EL0 arm a one-shot.
//
// Uses the EL1 virtual timer rather than the physical one. The virtual timer belongs to an EL1 OS
// whenever there is an EL2 above it, so hypervisors give it to guests directly: under Apple's
// Hypervisor.framework the physical timer is the host's and is emulated, and an emulated one-shot
// that falls behind reasserts its interrupt as soon as it is disarmed. When the kernel itself has
// EL2, start.S zeroes CNTVOFF_EL2 so both counters agree.

namespace desktop::kernel {

std::atomic<uint64_t> RealtimeClockOffset;
uint64_t CounterTicksInOneMicrosecond;

// The timer queue is portable except for where the deadline is programmed. The same declarations as
// in kernel/arch/x86_64/time.cpp: kernel/kernel/timer.cpp uses the queues and lock, and the port
// defines them.
static std::atomic<uint64_t> NextDueTime(-1);
// Boost's empty intrusive sets allocate nothing, but their constructors are not declared noexcept.
MaxTimerQueue TimerQueueMax; // NOLINT(bugprone-throwing-static-initialization)
MinTimerQueue TimerQueueMin; // NOLINT(bugprone-throwing-static-initialization)
Spinlock TimerQueueLock("timer queue", Irql::kTimer);

namespace {
constexpr uint64_t kTimerEnable = 1 << 0;
constexpr uint64_t kTimerMask = 1 << 1;

// CNTKCTL_EL1.EL0VCTEN: programs may read CNTVCT_EL0, and with it CNTFRQ_EL0.
constexpr uint64_t kUserVirtualCounter = 1 << 1;

unsigned TimerInterrupt;

// Timer interrupt count exposed for diagnostics.
std::atomic<uint64_t> TimerTicks;

uint64_t readCounter() {
  uint64_t count;

  // The isb orders the counter read, which could otherwise be satisfied before a preceding store;
  // spin loops measuring elapsed time notice this.
  asm volatile("isb\n"
               "mrs %0, cntvct_el0"
               : "=r"(count));

  return count;
}

// Arms the timer to fire `ticks` from now, by counting down.
void setTimerTicks(uint64_t ticks) {
  asm volatile("msr cntv_tval_el0, %0" ::"r"(ticks));
  asm volatile("msr cntv_ctl_el0, %0" ::"r"(kTimerEnable));
}

void disarmTimer() { asm volatile("msr cntv_ctl_el0, %0" ::"r"(kTimerMask)); }
} // namespace

void processTimers(void *context) {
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
    timer->close();

    previous = TimerQueueLock.acquire();
  }

  TimerQueueLock.release(previous);
}

namespace {
// The earliest time this processor must be interrupted: its own scheduling deadline, plus the
// machine's timer queue on the boot processor. processTimers services one global queue on one
// processor, so other processors do not arm for it.
uint64_t localDeadline() {
  auto deadline = uint64_t{currentPcb()->schedulerDeadline.load()};

  if (currentPcb()->number == 0) {
    deadline = std::min(deadline, NextDueTime.load());
  }

  return deadline;
}

// Programs this processor's comparator for localDeadline(), or leaves it masked if there is nothing
// to wait for.
//
// The caller is already at timer level. Everything that arms the timer reads the deadlines it arms
// from, and the interrupt handler doing so mid-way would arm for a deadline about to be
// overwritten.
void armLocalTimerAtTimerLevel() {
  assert(getIrql() >= Irql::kTimer);

  auto deadline = localDeadline();

  if (deadline == kNoDeadline) {
    disarmTimer();
    return;
  }

  auto now = getMonotonicTicks();
  setTimerTicks((deadline < now) ? 0 : (deadline - now) * CounterTicksInOneMicrosecond);
}

void setTimer(void *context) {
  InterruptProtection::Region protection(Irql::kTimer);
  armLocalTimerAtTimerLevel();
}

Dpc ProcessTimersDpc(processTimers);
Dpc SetTimerDpc(setTimer);

// Each processor arms its own comparator, so this arrives on the processor that asked. Only the
// boot processor services the machine's timer queue; the others only have their scheduling
// deadline.
bool timerIsr(void *) {
  TimerTicks.fetch_add(1, std::memory_order_relaxed);

  // Disarm first: the interrupt stays asserted while the comparator condition holds, so leaving it
  // armed would re-enter this handler as soon as the level drops.
  disarmTimer();

  auto now = getMonotonicTicks();

  // Clear the scheduling deadline before calling the scheduler, which picks what runs next and
  // requests a new deadline for it. Left in place, the expired deadline would keep the armed time
  // in the past and bring this handler straight back.
  auto &deadline = currentPcb()->schedulerDeadline;
  if (deadline.load() <= now) {
    deadline.store(kNoDeadline);
  }

  // The sampling profiler records what this interrupted while the processor stays busy, which
  // dispatchInterrupt says.
  auto *frame = currentPcb()->interruptedFrame;
  auto sample = samplingTimer(*frame, now);
  if (sample < deadline.load()) {
    deadline.store(sample);
  }

  // So does the lockup watchdog, which checks the level that code ran at: the mask it saved, in
  // the inverted sense getIrql reads it.
  auto interrupted =
      static_cast<Irql>(static_cast<unsigned>(Irql::kHigh) - (frame->previousIrql >> 4));
  auto check = lockupTimer(interrupted, frame, now);
  if (check < deadline.load()) {
    deadline.store(check);
  }

  if (currentPcb()->number == 0) {
    if (NextDueTime <= now) {
      NextDueTime = -1;
    }

    ProcessTimersDpc.queue();
  }

  armLocalTimerAtTimerLevel();

  // The other reason to set a timer. Expired quanta are only preempted here; every other path into
  // the scheduler is a thread becoming ready.
  reschedule();
  return true;
}
} // namespace

uint64_t getMonotonicTicks() { return readCounter() / CounterTicksInOneMicrosecond; }

uint64_t getRealtimeClock() {
  return getMonotonicTicks() + RealtimeClockOffset.load(std::memory_order_relaxed);
}

void setRealtimeClock(uint64_t microseconds) {
  RealtimeClockOffset.store(microseconds - getMonotonicTicks(), std::memory_order_relaxed);
  clockPageChanged();
}

void clockFigures(ClockPage &into) {
  // Programs may read CNTVCT_EL0, which CNTKCTL_EL1.EL0VCTEN allows; see initializeTimer.
  into.source = static_cast<uint32_t>(ClockSource::kVirtualCounter);
  into.ticksPerMicrosecond = CounterTicksInOneMicrosecond;
  into.monotonicOffset = 0;
  into.realtimeOffset = RealtimeClockOffset.load(std::memory_order_relaxed);
}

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

  installInterruptHandler(interrupt, timerIsr, nullptr);
  initializeProcessorTimer();

  DbgPrintf("Generic timer at %lu Hz on interrupt %u", frequency, interrupt);
}

// The comparator and interrupt are per processor: CNTV_CTL_EL0 and CNTV_CVAL_EL0 are per-processor
// registers, and the timer is a private interrupt in the processor's own redistributor. The
// frequency and interrupt number above are machine-wide and read once.
void initializeProcessorTimer() {
  // Masked until a deadline is requested; enabling it with nothing to fire for would only assert
  // the line.
  asm volatile("msr cntv_ctl_el0, %0" ::"r"(kTimerMask));

  // Programs may read the virtual counter and its frequency, as they may read the time-stamp
  // counter on x86-64 and as Linux lets them; libraries such as abseil read it for cycle counts.
  // The physical counter, the timers and the event stream stay the kernel's. The register's reset
  // value is unknown, and under Hypervisor.framework it traps the read.
  asm volatile("msr cntkctl_el1, %0" ::"r"(kUserVirtualCounter));

  enableInterrupt(TimerInterrupt, Irql::kTimer);
}

// Number of timer interrupts, so boot can verify the interrupt arrives before the scheduler exists.
uint64_t timerTickCount() { return TimerTicks.load(std::memory_order_relaxed); }

void requestTimer(uint64_t microseconds) {
  for (;;) {
    auto current = NextDueTime.load();

    // Already due before then; nothing to change.
    if (current <= microseconds) {
      return;
    }

    if (!NextDueTime.compare_exchange_weak(current, microseconds)) {
      cpuRelax();
      continue;
    }

    // The boot processor services the queue.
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
} // namespace desktop::kernel

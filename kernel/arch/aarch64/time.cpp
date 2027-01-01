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
#include <arch/interrupt_controller.h>
#include <arch/performance.h>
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
// to be measured, CNTVCT_EL0 is the count, and a timer's TVAL and CTL registers arm a one-shot.
//
// Uses the EL1 virtual timer when there is an EL2 above the kernel. The virtual timer belongs to an
// EL1 OS whenever there is, so hypervisors give it to guests directly: under Apple's
// Hypervisor.framework the physical timer is the host's and is emulated, and an emulated one-shot
// that falls behind reasserts its interrupt as soon as it is disarmed.
//
// When the kernel has EL2 itself, it is that hypervisor: the virtual timer is its guests', and it
// uses the physical one, as Linux does in the same place (kernel/guests.md#aarch64). start.S zeroes
// CNTVOFF_EL2 so both counters agree, and the count read is the virtual one either way.

namespace desktop::kernel {

std::atomic<uint64_t> RealtimeClockOffset;
CounterRate VirtualCounterRate;

namespace {
constexpr uint64_t kTimerEnable = 1 << 0;
constexpr uint64_t kTimerMask = 1 << 1;

// CNTKCTL_EL1.EL0VCTEN: programs may read CNTVCT_EL0, and with it CNTFRQ_EL0.
constexpr uint64_t kUserVirtualCounter = 1 << 1;

unsigned TimerInterrupt;

// Whether the timer is the physical one.
bool PhysicalTimer;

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
  if (PhysicalTimer) {
    asm volatile("msr cntp_tval_el0, %0" ::"r"(ticks));
    asm volatile("msr cntp_ctl_el0, %0" ::"r"(kTimerEnable));
  } else {
    asm volatile("msr cntv_tval_el0, %0" ::"r"(ticks));
    asm volatile("msr cntv_ctl_el0, %0" ::"r"(kTimerEnable));
  }
}

void disarmTimer() {
  if (PhysicalTimer) {
    asm volatile("msr cntp_ctl_el0, %0" ::"r"(kTimerMask));
  } else {
    asm volatile("msr cntv_ctl_el0, %0" ::"r"(kTimerMask));
  }
}

// Programs this processor's comparator for nextLocalDeadline(), or leaves it masked if there is
// nothing to wait for.
//
// The caller is already at timer level. Everything that arms the timer reads the deadlines it arms
// from, and the interrupt handler doing so mid-way would arm for a deadline about to be
// overwritten.
void armLocalTimerAtTimerLevel() {
  assert(getIrql() >= Irql::kTimer);

  auto deadline = nextLocalDeadline();

  if (deadline == kNoDeadline) {
    disarmTimer();
    return;
  }

  auto now = getMonotonicTicks();
  if (deadline <= now) {
    setTimerTicks(0);
    return;
  }

  // The register takes a signed 32-bit count, so a later deadline fires early and the handler arms
  // for the rest. An hour is more than it holds at any rate, and keeps the conversion from
  // overflowing.
  constexpr uint64_t kHour = 3600000000;
  auto ticks = VirtualCounterRate.counts(std::min(deadline - now, kHour));
  setTimerTicks(std::min(ticks, uint64_t{INT32_MAX}));
}

// Each processor arms its own comparator, so this arrives on the processor that asked: for its
// scheduling deadline, or for its promise to look at the machine's timer queue.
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

  // So does the lockup watchdog, which checks the level that code ran at.
  auto interrupted = static_cast<Irql>(frame->previousIrql);
  auto check = lockupTimer(interrupted, frame, now);
  if (check < deadline.load()) {
    deadline.store(check);
  }

  // And placement, which looks at whether a little processor's thread keeps it busy.
  auto look = placementTimer(now);
  if (look < deadline.load()) {
    deadline.store(look);
  }

  // And the frequency governor, which judges how busy the processor is.
  auto speed = performanceTimer(now);
  if (speed < deadline.load()) {
    deadline.store(speed);
  }

  // And the scheduler's look for starving threads.
  auto rescue = rescueTimer(now);
  if (rescue < deadline.load()) {
    deadline.store(rescue);
  }

  // Likewise for the timer queue: a promise that has come due is taken over by the look this
  // queues, and one still in the future means the comparator fired early and arming requests the
  // remainder.
  timerQueueInterrupt(now);

  armLocalTimerAtTimerLevel();

  // The other reason to set a timer. Expired quanta are only preempted here; every other path into
  // the scheduler is a thread becoming ready.
  reschedule();
  return true;
}
} // namespace

uint64_t getMonotonicTicks() { return VirtualCounterRate.microseconds(readCounter()); }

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
  into.frequency = VirtualCounterRate.hertz();
  into.multiplier = VirtualCounterRate.multiplier();
  into.counterOffset = 0;
  into.realtimeOffset = RealtimeClockOffset.load(std::memory_order_relaxed);
}

void stall(uint64_t microseconds) {
  auto start = getMonotonicTicks();
  while ((getMonotonicTicks() - start) < microseconds) {
    cpuRelax();
  }
}

void initializeTimer(unsigned interrupt, bool physical) {
  uint64_t frequency;
  asm volatile("mrs %0, cntfrq_el0" : "=r"(frequency));

  if (!frequency) {
    panic("The generic timer does not state its frequency");
  }

  if (frequency <= 1000000) {
    panic("The generic timer is too slow to measure microseconds");
  }
  VirtualCounterRate = CounterRate(frequency);

  TimerInterrupt = interrupt;
  PhysicalTimer = physical;

  installInterruptHandler(interrupt, timerIsr, nullptr);
  initializeProcessorTimer();

  DbgPrintf("Generic timer at %lu Hz on interrupt %u, %s", frequency, interrupt,
            physical ? "physical" : "virtual");
}

// The comparator and interrupt are per processor: CNTV_CTL_EL0 and CNTV_CVAL_EL0 are per-processor
// registers, and the timer is a private interrupt in the processor's own redistributor. The
// frequency and interrupt number above are machine-wide and read once.
void initializeProcessorTimer() {
  // Masked until a deadline is requested; enabling it with nothing to fire for would only assert
  // the line. Both, since a timer the kernel does not use is a guest's.
  asm volatile("msr cntv_ctl_el0, %0" ::"r"(kTimerMask));
  if (PhysicalTimer) {
    asm volatile("msr cntp_ctl_el0, %0" ::"r"(kTimerMask));
  }

  // Programs may read the virtual counter and its frequency, as they may read the time-stamp
  // counter on x86-64 and as Linux lets them; libraries such as abseil read it for cycle counts.
  // The physical counter, the timers and the event stream stay the kernel's. The register's reset
  // value is unknown, and under Hypervisor.framework it traps the read.
  asm volatile("msr cntkctl_el1, %0" ::"r"(kUserVirtualCounter));

  enableInterrupt(TimerInterrupt, Irql::kTimer);
}

// Number of timer interrupts, so boot can verify the interrupt arrives before the scheduler exists.
uint64_t timerTickCount() { return TimerTicks.load(std::memory_order_relaxed); }

void rearmLocalTimer() {
  InterruptProtection::Region protection(std::max(getIrql(), Irql::kTimer));
  armLocalTimerAtTimerLevel();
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

} // namespace desktop::kernel

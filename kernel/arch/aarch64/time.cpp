/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Timekeeping
 *   Desktop Kernel Core Component
 **********************************************************/
#include <algorithm>
#include <arch/context.h>
#include <arch/gic.h>
#include <arch/time.h>
#include <atomic>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/process.h>
#include <kernel/processor.h>
#include <kernel/timer.h>

// The ARM generic timer, which is a good deal less work than the x86-64 counterpart: CNTFRQ_EL0
// states the frequency rather than leaving it to be measured against another clock, CNTVCT_EL0 is
// the count, and CNTV_TVAL_EL0 with CNTV_CTL_EL0 arm a one-shot.
//
// The EL1 virtual timer rather than the physical one. The virtual timer is the one an operating
// system at EL1 owns whenever there is an EL2 above it, which is why it is the timer a hypervisor
// gives the guest directly: under Apple's Hypervisor.framework the physical timer is the host's and
// is emulated for the guest, and an emulated one-shot that cannot keep up asserts its interrupt
// again the moment it is disarmed. Where the kernel is the thing with an EL2, start.S zeroes
// CNTVOFF_EL2, so the two counters agree and nothing else has to know which one this is.

namespace desktop::kernel {

uint64_t RealtimeClockOffset;
uint64_t CounterTicksInOneMicrosecond;

// The timer queue, which is portable in everything but where the deadline is programmed. These are
// the same declarations kernel/arch/x86_64/time.cpp carries, for the same reason: the queues and
// their lock are named by kernel/kernel/timer.cpp and defined by whichever port is built.
static std::atomic<uint64_t> NextDueTime(-1);
// Boost's empty intrusive sets allocate nothing, but their constructors are not declared noexcept.
MaxTimerQueue TimerQueueMax; // NOLINT(bugprone-throwing-static-initialization)
MinTimerQueue TimerQueueMin; // NOLINT(bugprone-throwing-static-initialization)
Spinlock TimerQueueLock(Irql::kTimer);

namespace {
constexpr uint64_t kTimerEnable = 1 << 0;
constexpr uint64_t kTimerMask = 1 << 1;

unsigned TimerInterrupt;

// Timer interrupt count exposed for diagnostics.
std::atomic<uint64_t> TimerTicks;

uint64_t readCounter() {
  uint64_t count;

  // isb because the counter read is not ordered against anything by itself: without it the read can
  // be satisfied from before a preceding store, which is exactly the kind of thing a spin loop
  // measuring elapsed time notices.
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
    auto timer = TimerQueueMin.begin();

    // Stop once the earliest minimum expiration is still in the future, and ask for a deadline at
    // the earliest maximum instead.
    //
    // The expiration is read out before the lock goes, and the lock goes before the timer is asked
    // for: requestTimer queues a deferred procedure call, which is more than a queue lock held at
    // timer level should cover.
    if (timer->getMinExpiration() > now) {
      auto expiration = TimerQueueMax.begin()->getMaxExpiration();
      TimerQueueLock.release(previous);
      requestTimer(expiration);
      return;
    }

    TimerQueueMin.erase(TimerQueueMin.begin());
    auto range = TimerQueueMax.equal_range(*timer);
    for (auto itr = range.first; itr != range.second; ++itr) {
      if (&(*itr) == &(*timer)) {
        TimerQueueMax.erase(itr);
        break;
      }
    }

    TimerQueueLock.release(previous);

    timer->maxExpiration_ = 0;
    timer->minExpiration_ = 0;
    timer->signal();
    timer->close();

    previous = TimerQueueLock.acquire();
  }

  TimerQueueLock.release(previous);
}

namespace {
// The earliest thing this processor has to be interrupted for: its own scheduling deadline, and on
// the boot processor the machine's timer queue as well. The queue is one processor's to service --
// processTimers walks a single global queue -- so no other processor arms for it.
uint64_t localDeadline() {
  auto deadline = uint64_t{currentPcb()->schedulerDeadline.load()};

  if (currentPcb()->number == 0) {
    deadline = std::min(deadline, NextDueTime.load());
  }

  return deadline;
}

// Programs this processor's comparator for whatever localDeadline() now says, or leaves it masked
// when there is nothing to be interrupted for.
//
// The caller is already at timer level. Everything that arms the timer also reads the deadlines it
// is armed from, and the interrupt handler doing so in the middle of this would arm for a deadline
// that is about to be overwritten.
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

// Every processor arms its own comparator, so this arrives on whichever one asked. Only the boot
// processor has the machine's timer queue to answer for; the rest are here for their own scheduling
// deadline alone.
bool timerIsr(void *) {
  TimerTicks.fetch_add(1, std::memory_order_relaxed);

  // Disarm first: the interrupt stays asserted for as long as the comparator condition holds, so
  // leaving it armed would re-enter this the moment the level is lowered.
  disarmTimer();

  auto now = getMonotonicTicks();

  // Given up before the scheduler is asked for anything, because what the scheduler does next is
  // decide what runs here and ask for a fresh deadline for it. Left standing, a deadline already
  // passed would hold the armed time in the past and bring this handler straight back.
  auto &deadline = currentPcb()->schedulerDeadline;
  if (deadline.load() <= now) {
    deadline.store(kNoDeadline);
  }

  if (currentPcb()->number == 0) {
    if (NextDueTime <= now) {
      NextDueTime = -1;
    }

    ProcessTimersDpc.queue();
  }

  armLocalTimerAtTimerLevel();

  // The other reason a timer is ever set. A thread whose quantum is up is preempted from here and
  // nowhere else: every other path into the scheduler runs because a thread became ready.
  reschedule();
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

  installInterruptHandler(interrupt, timerIsr, nullptr);
  initializeProcessorTimer();

  DbgPrintf("Generic timer at %lu Hz on interrupt %u", frequency, interrupt);
}

// The comparator and the interrupt, both of which belong to one processor: CNTV_CTL_EL0 and
// CNTV_CVAL_EL0 are per-processor registers, and the timer arrives as a private interrupt, which
// lives in that processor's own redistributor. The frequency and the interrupt number above are the
// machine's and are read once.
void initializeProcessorTimer() {
  // Masked until something asks for a deadline. The condition is armed with the count, and leaving
  // it enabled with nothing to fire for would only assert the line.
  asm volatile("msr cntv_ctl_el0, %0" ::"r"(kTimerMask));

  enableInterrupt(TimerInterrupt, Irql::kTimer);
}

// How many times the timer has fired. Exists so that boot can prove the interrupt arrives before
// there is a scheduler to notice it.
uint64_t timerTickCount() { return TimerTicks.load(std::memory_order_relaxed); }

void requestTimer(uint64_t microseconds) {
  for (;;) {
    auto current = NextDueTime.load();

    // Already due to fire before then, so there is nothing to ask for.
    if (current <= microseconds) {
      return;
    }

    if (!NextDueTime.compare_exchange_weak(current, microseconds)) {
      cpuRelax();
      continue;
    }

    // The boot processor, which is what services the queue.
    SetTimerDpc.queue(0);
    return;
  }
}

void requestPreemption(uint64_t microseconds) {
  // At timer level for the whole of it, so that the handler cannot land between lowering the
  // deadline and arming for it and leave the timer armed for the deadline this one replaced.
  InterruptProtection::Region protection(Irql::kTimer);

  auto &deadline = currentPcb()->schedulerDeadline;

  // This processor's own field, so the only thing that can be racing is this processor's timer
  // handler, which the level above has shut out. A plain compare and store is enough.
  if (microseconds < deadline.load()) {
    deadline.store(microseconds);
  }

  armLocalTimerAtTimerLevel();
}

void sleep(uint64_t minTime, uint64_t maxTime) {
  auto timer = currentThread()->timer_;
  timer->set(Timer::Type::kRelative, minTime, maxTime);
  timer->wait();

  // The wait can end without the timer having fired, since a thread asked to terminate is taken out
  // of it. Left armed, it would be a deadline the thread's next wait has to work around.
  timer->cancel();
}
} // namespace desktop::kernel

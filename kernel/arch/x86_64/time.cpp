/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Time support
 *   Desktop Kernel Core Component
 **********************************************************/
#include <algorithm>
#include <arch/apic.h>
#include <arch/context.h>
#include <arch/time.h>
#include <cstdio>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/process.h>
#include <kernel/processor.h>
#include <kernel/timer.h>
#include <x86intrin.h>

namespace desktop::kernel {

static std::atomic<uint64_t> NextDueTime(-1);
uint64_t RealtimeClockOffset;
// Boost's empty intrusive sets allocate nothing, but their constructors are not declared noexcept.
MaxTimerQueue TimerQueueMax; // NOLINT(bugprone-throwing-static-initialization)
MinTimerQueue TimerQueueMin; // NOLINT(bugprone-throwing-static-initialization)
Spinlock TimerQueueLock(Irql::kTimer);
uint64_t TscCyclesInOneMicrosecond;

void processTimers(void *context) {
  assert(currentPcb()->number == 0);

  auto now = getMonotonicTicks();

  auto previous = TimerQueueLock.acquire();
  while (!TimerQueueMin.empty()) {
    auto timer = TimerQueueMin.begin();

    // Stop processing timers once the minimum expiration time is beyond the current time. Set
    // a CPU timer for the earlier max expiration time.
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

    // Reset the timer to its initial state.
    timer->maxExpiration_ = 0;
    timer->minExpiration_ = 0;

    // Signal the timer, thereby awakening all waiters.
    timer->signal();

    // Release the reference taken when the timer was added to the queue.
    timer->close();

    previous = TimerQueueLock.acquire();
  }
  TimerQueueLock.release(previous);
}

// The earliest thing this processor has to be interrupted for: its own scheduling deadline, and on
// the boot processor the machine's timer queue as well. The queue is one processor's to service --
// processTimers walks a single global queue -- so no other processor arms for it.
static uint64_t localDeadline() {
  auto deadline = uint64_t{currentPcb()->schedulerDeadline.load()};

  if (currentPcb()->number == 0) {
    deadline = std::min(deadline, NextDueTime.load());
  }

  return deadline;
}

// Programs this processor's comparator for whatever localDeadline() now says, or stops it when
// there is nothing left to be interrupted for. An initial count of zero stops the timer rather than
// firing it, which is why nothing pending has to be spelled out rather than falling out of the
// arithmetic.
//
// The caller is already at timer level. Everything that arms the timer also reads the deadlines it
// is armed from, and the handler doing so in the middle of this would arm for a deadline that is
// about to be overwritten.
static void armLocalTimerAtTimerLevel() {
  assert(getIrql() >= Irql::kTimer);

  auto deadline = localDeadline();

  if (deadline == kNoDeadline) {
    stopApicTimer();
    return;
  }

  auto now = getMonotonicTicks();

  // A deadline in the past asks for the soonest the timer can manage rather than none at all.
  setApicTimer((deadline < now) ? 0 : (deadline - now));
}

static void setTimer(void *context) {
  assert(currentPcb()->number == 0);

  InterruptProtection::Region protection(Irql::kTimer);
  armLocalTimerAtTimerLevel();
}

static Dpc ProcessTimersDpc(processTimers);
static Dpc SetTimerDpc(setTimer);

uint64_t getMonotonicTicks() { return __rdtsc() / TscCyclesInOneMicrosecond; }

uint64_t getRealtimeClock() { return getMonotonicTicks() + RealtimeClockOffset; }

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

    // Set the timer on the BSP, which is the processor that services the queue.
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

void stall(uint64_t microseconds) {
  auto start = getMonotonicTicks();
  while ((getMonotonicTicks() - start) < microseconds) {
    _mm_pause();
  }
}

// Every processor arms its own comparator, so this arrives on whichever one asked. Only the boot
// processor has the machine's timer queue to answer for; the rest are here for their own scheduling
// deadline alone.
void timerHandler(TrapFrame *frame) {
  auto now = getMonotonicTicks();

  // Given up before the scheduler is asked for anything, because what the scheduler does next is
  // decide what runs here and ask for a fresh deadline for it. Left standing, a deadline already
  // passed would hold the armed time in the past and bring this handler straight back.
  //
  // A deadline still in the future is one the comparator ran early against -- the count is scaled
  // and can land a fraction short -- and it stays, so that arming below asks for the rest of it.
  auto &deadline = currentPcb()->schedulerDeadline;
  if (deadline.load() <= now) {
    deadline.store(kNoDeadline);
  }

  if (currentPcb()->number == 0) {
    // The same for the timer queue: expired means the deferred call below owns it from here, and
    // unexpired means this was an early wake and the arming below asks for the remainder.
    if (NextDueTime <= now) {
      NextDueTime = -1;
    }

    ProcessTimersDpc.queue();
  }

  armLocalTimerAtTimerLevel();

  // The other reason a timer is ever set. A thread whose quantum is up is preempted from here,
  // and nowhere else: every other path into the scheduler runs because a thread became ready.
  reschedule();
}
} // namespace desktop::kernel

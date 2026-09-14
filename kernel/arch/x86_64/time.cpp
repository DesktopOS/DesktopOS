/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Time support
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/apic.h>
#include <arch/context.h>
#include <arch/time.h>
#include <kernel/debug.h>
#include <kernel/kernel.h>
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

// How often this processor says it is still running, in microseconds, and when it last did. Zero
// unless the boot command line asked, because a working machine has nothing to learn from it.
//
// Bring-up only, and worth the handful of lines for one reason: timers are processed here and
// nowhere else, so a machine that has stopped saying this has stopped running timers for every
// program on it, and one that keeps saying it while a program waits forever has a problem somewhere
// that is not the clock. Those are very different faults and nothing else distinguishes them on a
// machine whose only output is its screen.
uint64_t HeartbeatInterval;
static uint64_t LastHeartbeat;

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

static void setTimer(void *context) {
  assert(currentPcb()->number == 0);

  auto next = NextDueTime.load();
  auto now = getMonotonicTicks();

  if (next < now) {
    // If the timer is due in the past, set the APIC timer to fire immediately.
    setApicTimer(0);
  } else {
    // SetApicTimer operates on a millisecond granularity.
    setApicTimer((next - now + 999) / 1000);
  }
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

    // Set the timer on the BSP.
    SetTimerDpc.queue(0);
    return;
  }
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

void timerHandler(TrapFrame *frame) {
  assert(currentPcb()->number == 0);

  auto now = getMonotonicTicks();

  // If the next due time is now or in the past, this handler will process all events up to the
  // present time, and the next due time is reset to infinity. Otherwise, set the APIC timer again
  // in case we woke early (i.e. the APIC timer ran fast).
  if (NextDueTime <= now) {
    NextDueTime = -1;
  } else {
    setTimer(nullptr);
  }

  if (HeartbeatInterval && (now - LastHeartbeat >= HeartbeatInterval)) {
    LastHeartbeat = now;
    DbgPrintf("Heartbeat: %llu us, interrupted rip %p, cs %lx",
              static_cast<unsigned long long>(now), reinterpret_cast<void *>(frame->rip),
              frame->cs);
  }

  // Process expired timers.
  ProcessTimersDpc.queue();

  // The other reason a timer is ever set. A thread whose quantum is up is preempted from here, and
  // nowhere else: every other path into the scheduler runs because a thread became ready.
  reschedule();
}
} // namespace desktop::kernel

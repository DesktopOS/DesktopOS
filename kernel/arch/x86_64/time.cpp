/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Time support
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/kernel.h>

namespace desktop::kernel {

static std::atomic<uint64_t> NextDueTime(-1);
uint64_t RealtimeClockOffset;
MaxTimerQueue TimerQueueMax;
MinTimerQueue TimerQueueMin;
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
      DbgPrintf("Early return: current %lu, new %lu", current, microseconds);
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
  auto timer = currentPcb()->currentThread->timer_;
  timer->set(Timer::Type::kRelative, minTime, maxTime);
  timer->wait();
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

  // Update the quantum counters for each processor. The quantum may be updated while this handler
  // is in progress.
  for (auto pcb = Processors->begin(); pcb != Processors->end(); ++pcb) {
    updateQuantum(*pcb);
  }

  // Process expired timers.
  ProcessTimersDpc.queue();
}

void updateQuantum(ProcessorControlBlock *pcb) {
  // The quantum may be updated while this handler is in progress.
  auto lastTick = pcb->lastQuantumTick.load();
  auto now = getMonotonicTicks();
  auto quantum = pcb->quantum.load();

  if (now < lastTick) {
    return;
  }

  if (!pcb->quantum.compare_exchange_strong(quantum, quantum + now - lastTick)) {
    return;
  }

  pcb->lastQuantumTick.compare_exchange_strong(lastTick, now);
}
} // namespace desktop::kernel

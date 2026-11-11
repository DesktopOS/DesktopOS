/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Timer class
 *   Desktop Kernel Core Component
 **********************************************************/
#include <algorithm>
#include <atomic>
#include <kernel/kernel.h>
#include <kernel/lockup.h>
#include <kernel/process.h>
#include <kernel/processor.h>
#include <kernel/timer.h>
#include <utility>

// Timer objects, and the machine's timer queue, which every processor serves. See
// kernel/time.md#timers.
namespace desktop::kernel {
namespace {
// Pending timers, ordered by each end of their expiry window.
//
// Boost's empty intrusive sets allocate nothing, but their constructors are not declared noexcept.
MaxTimerQueue TimerQueueMax; // NOLINT(bugprone-throwing-static-initialization)
MinTimerQueue TimerQueueMin; // NOLINT(bugprone-throwing-static-initialization)

// At timer level, so a processor holding it arms its comparator for a promise before its own timer
// interrupt can see the promise made.
Spinlock TimerQueueLock("timer queue", Irql::kTimer);

// The queue's earliest minimum and maximum expirations, or kNoDeadline while it is empty, so the
// timer interrupt and the idle loop can tell without the lock whether the queue needs them. Written
// under TimerQueueLock whenever the queue changes; a reader that sees an old value only misses a
// chance to expire a timer early, or withdraws a promise later.
std::atomic<uint64_t> FirstMin(kNoDeadline);
std::atomic<uint64_t> FirstMax(kNoDeadline);

// No later than the earliest time some processor will look at the queue: the earliest promise
// (ProcessorControlBlock::timerQueueDue), or earlier while a processor whose promise came due has
// its look queued, since that look promises again for whatever is left. A timer that must fire no
// earlier needs no promise of its own. Under TimerQueueLock.
uint64_t Covered = kNoDeadline;

// The default slack's share of the interval, as a divisor, and its cap in microseconds, for each of
// the arming thread's tiers. Chosen, not measured; see kernel/time.md#slack.
struct SlackTier {
  uint64_t divisor;
  uint64_t cap;
};
constexpr SlackTier kInteractiveSlack = {64, 50};
constexpr SlackTier kNormalSlack = {8, 1'000};
constexpr SlackTier kBackgroundSlack = {4, 100'000};

// Records the queue's first expirations after a change. Under TimerQueueLock.
void noteQueueChanged() {
  FirstMin.store(TimerQueueMin.empty() ? kNoDeadline : TimerQueueMin.begin()->getMinExpiration(),
                 std::memory_order_relaxed);
  FirstMax.store(TimerQueueMax.empty() ? kNoDeadline : TimerQueueMax.begin()->getMaxExpiration(),
                 std::memory_order_relaxed);
}

// The earliest promise any processor has made. Under TimerQueueLock.
uint64_t earliestPromise() {
  auto earliest = kNoDeadline;
  for (uint_fast32_t number = 0; number < processorCount(); ++number) {
    auto due = pcb(static_cast<int>(number))->timerQueueDue.load(std::memory_order_relaxed);
    earliest = std::min<uint64_t>(earliest, due);
  }

  return earliest;
}

// Makes this processor's promise `due` and arms its comparator for it. Under TimerQueueLock, which
// is at timer level, so the comparator is armed before this processor's timer interrupt, or any
// processor relying on the promise, can act on it.
void promise(ProcessorControlBlock &self, uint64_t due) {
  self.timerQueueDue.store(due, std::memory_order_relaxed);
  rearmLocalTimer();
}

// Leaves the queue covered after this processor looked at it or found it changed: withdraws this
// processor's own promise if nothing in the queue still needs it, and promises the queue's earliest
// maximum expiration itself if no other processor has. Under TimerQueueLock.
void coverLocked(ProcessorControlBlock &self) {
  auto first = FirstMax.load(std::memory_order_relaxed);
  auto mine = self.timerQueueDue.load(std::memory_order_relaxed);
  auto due = mine;

  // Nothing queued must fire by then: this look kept the promise, or the timer it was made for was
  // cancelled or expired early by a processor that was awake. Withdrawn first, so the others'
  // promises decide whether one is still needed.
  if (due < first) {
    due = kNoDeadline;
    self.timerQueueDue.store(due, std::memory_order_relaxed);
  }

  Covered = earliestPromise();
  if (first < Covered) {
    due = first;
    Covered = first;
  }

  if (due != mine) {
    promise(self, due);
  }
}
} // namespace

uint64_t defaultSlack(uint64_t interval) {
  auto tier = kNormalSlack;

  // No thread is current until the process manager starts; what is armed before that is the
  // kernel's own.
  if (auto *thread = currentThread()) {
    constexpr auto kNormalLevel = static_cast<int>(Process::Priority::kNormal);
    auto level = static_cast<int>(thread->getAbsolutePriority());
    auto latency = thread->getLatency();

    if ((latency == Thread::Latency::kInteractive) || (level > kNormalLevel)) {
      tier = kInteractiveSlack;
    } else if ((latency == Thread::Latency::kBackground) || (level < kNormalLevel)) {
      tier = kBackgroundSlack;
    }
  }

  return std::min(interval / tier.divisor, tier.cap);
}

uint64_t nextLocalDeadline() {
  auto &self = *currentPcb();
  return std::min<uint64_t>(self.schedulerDeadline.load(),
                            self.timerQueueDue.load(std::memory_order_relaxed));
}

// A look at the queue: expires every timer whose window has opened, then leaves the rest covered.
// Runs on whichever processor asked, as its deferred call from its timer interrupt or from its idle
// loop.
void processTimers(void *) {
  auto &self = *currentPcb();
  auto now = getMonotonicTicks();

  auto previous = TimerQueueLock.acquire();
  while (!TimerQueueMin.empty()) {
    auto *timer = &*TimerQueueMin.begin();

    // Stop at the first timer whose window has not opened; coverLocked arranges a look by the
    // earliest maximum.
    if (timer->getMinExpiration() > now) {
      break;
    }

    auto generation = timer->takeExpired();
    TimerQueueLock.release(previous);

    // Signal the timer, thereby awakening all waiters, unless it was set again or cancelled since.
    timer->expire(generation);

    // Release the reference taken when the timer was added to the queue.
    timer->close();

    previous = TimerQueueLock.acquire();
  }

  coverLocked(self);
  TimerQueueLock.release(previous);
}

void timerQueueInterrupt(uint64_t now) {
  auto &self = *currentPcb();
  auto look = false;

  // A promise that has come due is kept by the look queued below, which promises again for whatever
  // is left. Withdrawn here, not there, so arming after this handler does not ask for the interrupt
  // being answered. Covered is left alone: it still says this processor will look, which it is
  // about to. The lock is not needed: only this processor writes its promise, and it holds the lock
  // at this level whenever it does.
  if (self.timerQueueDue.load(std::memory_order_relaxed) <= now) {
    self.timerQueueDue.store(kNoDeadline, std::memory_order_relaxed);
    look = true;
  }

  // A timer can also have come due while this processor was interrupted for something else. It is
  // awake anyway, so it expires the timer within its slack.
  if (look || (FirstMin.load(std::memory_order_relaxed) <= now)) {
    self.timerQueueDpc.queue();
  }
}

void timerQueueIdle() {
  auto &self = *currentPcb();

  // This processor is awake now, so it expires whatever has come due rather than leaving it to the
  // processor that promised to look at its maximum. With a deferred call's bookkeeping, which is
  // what the look is anywhere else: the lockup watchdog checks an idle processor running one, and a
  // wake is credited to it.
  if (FirstMin.load(std::memory_order_relaxed) <= getMonotonicTicks()) {
    InterruptProtection::Region region(Irql::kDispatch);
    auto woke = lockupWake();
    auto outer = std::exchange(self.servicing, reinterpret_cast<const void *>(&processTimers));
    processTimers(nullptr);
    self.servicing = outer;
    lockupRest(woke);
    return;
  }

  // A promise nothing queued needs any more, as when the timer it was made for was cancelled, would
  // wake this processor for nothing.
  auto mine = self.timerQueueDue.load(std::memory_order_relaxed);
  if ((mine != kNoDeadline) && (FirstMax.load(std::memory_order_relaxed) > mine)) {
    Spinlock::Region queue(TimerQueueLock);
    coverLocked(self);
  }
}

#ifdef DBG
void leaveTimerQueue(unsigned to) {
  {
    Spinlock::Region queue(TimerQueueLock);
    currentPcb()->timerQueueDue.store(kNoDeadline, std::memory_order_relaxed);
    Covered = earliestPromise();
  }

  // Its look promises again for whatever the queue still needs.
  pcb(static_cast<int>(to))->timerQueueDpc.queue(static_cast<int>(to));
}
#endif

void sleep(uint64_t duration, uint64_t slack) {
  auto timer = currentThread()->timer_;
  timer->set(Timer::Type::kRelative, duration, slack);
  timer->wait();

  // The wait can end without the timer firing, since a thread asked to terminate is removed from
  // it. Left armed, it would interfere with the thread's next wait.
  timer->cancel();
}

Timer::Timer() : Object(Wait::kSignalled, kSignalReady), maxExpiration_(0), minExpiration_(0) {}

Timer::~Timer() {}

TimerRef Timer::create() { return (new Timer())->makeShared<Timer>(); }

uint64_t Timer::getMaxExpiration() const { return maxExpiration_; }

uint64_t Timer::getMinExpiration() const { return minExpiration_; }

void Timer::set(Type type, uint64_t expiration, uint64_t slack) {
  Notifications pending;
  auto requeued = false;
  auto replaced = false;
  auto passed = false;

  {
    // The object lock first, since a waiter registers under it and the expiry signals under it (see
    // expire); the queue lock is the higher level.
    Spinlock::Region object(lock_);

    // Reset to unsignalled; waits from here on block.
    unsignalLocked();

    {
      Spinlock::Region queue(TimerQueueLock);

      // Replaces the previous setting, including an expiry processTimers has taken but not yet
      // signalled: the caller is saying when it next wants to be notified.
      ++generation_;
      expiring_ = false;
      replaced = TimerMinHook::is_linked();
      if (replaced) {
        TimerQueueMin.erase(MinTimerQueue::s_iterator_to(*this));
        TimerQueueMax.erase(MaxTimerQueue::s_iterator_to(*this));
      }

      creationTime_ = getMonotonicTicks();
      type_ = type;

      // Expiration times are stored as absolute times.
      auto earliest = (type == Type::kRelative) ? creationTime_ + expiration : expiration;
      if (slack == kDefaultSlack) {
        slack = defaultSlack((earliest > creationTime_) ? (earliest - creationTime_) : 0);
      }

      if (earliest <= creationTime_) {
        minExpiration_ = 0;
        maxExpiration_ = 0;
        passed = true;
      } else {
        // A slack too large to add means the timer may fire any time after it.
        minExpiration_ = earliest;
        maxExpiration_ = (slack < kNoDeadline - earliest) ? (earliest + slack) : kNoDeadline;

        // The queues hold a reference, released when the timer expires. A timer that was already
        // queued keeps the one it has.
        if (!replaced) {
          reference();
        }

        TimerQueueMax.insert(*this);
        TimerQueueMin.insert(*this);
        requeued = true;

        // This processor is awake, so it promises to look by the latest this timer may fire, unless
        // some processor already will by then. No other processor needs interrupting.
        if (maxExpiration_ < Covered) {
          Covered = maxExpiration_;
          promise(*currentPcb(), maxExpiration_);
        }
      }

      if (replaced || requeued) {
        noteQueueChanged();
      }
    }

    // The expiration has already passed, so signal now.
    if (passed) {
      signalLocked(1, INT_MAX, pending);
    }
  }

  pending.flush();

  // Outside the locks, since this may be the queues' last reference to a timer the caller no longer
  // holds either, and a destructor is arbitrary kernel code.
  if (replaced && !requeued) {
    close();
  }
}

bool Timer::cancel() {
  // Hold a reference, since what follows drops the queues' reference and this must survive to
  // report the result.
  TimerRef self(this);
  bool queued;
  bool armed;

  {
    Spinlock::Region object(lock_);
    Spinlock::Region queue(TimerQueueLock);

    queued = TimerMinHook::is_linked();
    armed = queued || expiring_;
    ++generation_;
    expiring_ = false;

    if (queued) {
      TimerQueueMin.erase(MinTimerQueue::s_iterator_to(*this));
      TimerQueueMax.erase(MaxTimerQueue::s_iterator_to(*this));
      minExpiration_ = 0;
      maxExpiration_ = 0;
      noteQueueChanged();
    }
  }

  // Outside the lock, since this may be the last reference and a destructor is arbitrary kernel
  // code.
  if (queued) {
    close();
  }

  return armed;
}

uint64_t Timer::takeExpired() {
  TimerQueueMin.erase(MinTimerQueue::s_iterator_to(*this));
  TimerQueueMax.erase(MaxTimerQueue::s_iterator_to(*this));
  minExpiration_ = 0;
  maxExpiration_ = 0;
  expiring_ = true;
  noteQueueChanged();
  return generation_;
}

void Timer::expire(uint64_t generation) {
  Notifications pending;

  {
    Spinlock::Region object(lock_);

    {
      Spinlock::Region queue(TimerQueueLock);
      if (!expiring_ || (generation != generation_)) {
        return;
      }

      expiring_ = false;
    }

    signalLocked(1, INT_MAX, pending);
  }

  pending.flush();
}
} // namespace desktop::kernel

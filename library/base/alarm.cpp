/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The real-time interval timer
 *   Desktop Base Library
 **********************************************************/
#include <atomic>
#include <base/signal.h>
#include <base/system/attention.h>
#include <base/system/futex.h>
#include <base/system/handle.h>
#include <base/system/object.h>
#include <base/system/time.h>
#include <errno.h>
#include <pthread.h>

// setitimer(ITIMER_REAL) and alarm(): a thread of the library's waits for the deadline and posts
// SIGALRM to the process's own attention object, where it takes the action sigaction chose like
// any other attention signal (see kernel/attention.md). The thread starts the first time a timer
// is armed and never ends; it runs no handlers, only posts.
//
// A kernel timer cannot post itself: its expiry runs where ending the process, the default for an
// alarm, is not allowed.
namespace desktop::base {
namespace {

pthread_mutex_t Lock = PTHREAD_MUTEX_INITIALIZER;

// When the timer next expires, on the monotonic clock, or zero when disarmed, and the period it is
// rearmed with after expiring. Under Lock.
uint64_t Deadline = 0;
uint64_t Interval = 0;

// Counts changes to the setting, so the thread's wait ends when one is made. The futex word.
std::atomic<int> Changes = 0;

std::atomic<bool> ThreadStarted = false;

uint64_t now() {
  uint64_t reading = 0;
  (void)clockGet(Clock::kMonotonic, &reading);
  return reading;
}

int *word() { return reinterpret_cast<int *>(&Changes); }

// `from` plus `span`, saturating at kDeadlineNever, which the thread waits for forever.
uint64_t after(uint64_t from, uint64_t span) {
  return (span > kDeadlineNever - from) ? kDeadlineNever : from + span;
}

void *serve(void *) {
  for (;;) {
    pthread_mutex_lock(&Lock);
    auto deadline = Deadline;
    auto seen = Changes.load();
    pthread_mutex_unlock(&Lock);

    // Ends at the deadline or when the setting changes, either way to look again.
    auto reached = now();
    if (!deadline || (reached < deadline)) {
      (void)futexWait(word(), seen, deadline ? deadline : kDeadlineNever, kNoFutexOwner);
      continue;
    }

    pthread_mutex_lock(&Lock);
    if (Deadline != deadline) {
      pthread_mutex_unlock(&Lock);
      continue;
    }

    // Periods that passed while nothing looked are one expiry, as a signal posted twice before it
    // is taken is one.
    if (Interval) {
      auto next = after(deadline, Interval);
      Deadline = (next > reached) ? next : after(reached, Interval);
    } else {
      Deadline = 0;
    }
    pthread_mutex_unlock(&Lock);

    // Ends the process here if SIGALRM has its default action.
    (void)attentionPost(kCurrentProcess, kSignalAlarm);
  }
  return nullptr;
}

bool startThread() {
  if (ThreadStarted.exchange(true)) {
    return true;
  }

  pthread_attr_t attributes;
  pthread_attr_init(&attributes);
  pthread_attr_setstacksize(&attributes, 64 * 1024);

  pthread_t thread;
  auto created = pthread_create(&thread, &attributes, serve, nullptr) == 0;
  pthread_attr_destroy(&attributes);
  if (!created) {
    ThreadStarted.store(false);
    return false;
  }

  pthread_setname_np(thread, "alarm");
  pthread_detach(thread);
  return true;
}

// What is left of the current setting. A deadline already passed but not yet posted reports one
// nanosecond, since zero would say the timer is disarmed. Lock is held.
void currentLocked(uint64_t reading, uint64_t *value, uint64_t *interval) {
  if (value) {
    *value = !Deadline ? 0 : ((Deadline > reading) ? Deadline - reading : 1);
  }
  if (interval) {
    *interval = Deadline ? Interval : 0;
  }
}
} // namespace

int setRealTimer(uint64_t value, uint64_t interval, uint64_t *oldValue, uint64_t *oldInterval) {
  if (value && !startThread()) {
    return EAGAIN;
  }

  pthread_mutex_lock(&Lock);
  auto reading = now();
  currentLocked(reading, oldValue, oldInterval);
  Deadline = value ? after(reading, value) : 0;
  Interval = value ? interval : 0;
  Changes.fetch_add(1);
  pthread_mutex_unlock(&Lock);

  (void)futexWake(word(), 1);
  return 0;
}

void realTimer(uint64_t *value, uint64_t *interval) {
  pthread_mutex_lock(&Lock);
  currentLocked(now(), value, interval);
  pthread_mutex_unlock(&Lock);
}
} // namespace desktop::base

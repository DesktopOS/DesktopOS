/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Waiting for something to come about
 *   Desktop Drivers
 **********************************************************/
#pragma once

#include <base/async.h>
#include <base/clock.h>
#include <base/executor.h>
#include <base/timer.h>
#include <base/waiters.h>
#include <chrono>

namespace desktop::bluetooth {
// Hears that something may have changed, for coroutines that wait until something is so, for a time
// at most.
class Events {
public:
  explicit Events(base::Executor &executor) : executor_(executor), waiters_(executor) {}

  void notify() { waiters_.notify(); }

  // Waits until `done`, for at most `most`, and answers whether it is.
  template <typename Done> base::Async<bool> until(std::chrono::nanoseconds most, Done done) {
    auto deadline = base::deadlineAfter(most);
    if (!done()) {
      executor_.spawn(wakeAfter(most));
    }
    while (!done()) {
      if (base::MonotonicClock::now() >= deadline) {
        co_return false;
      }
      co_await waiters_;
    }
    co_return true;
  }

  // Whether no wait's time is still running, before which this may not go.
  bool idle() const { return !timing_; }

private:
  base::Task wakeAfter(std::chrono::nanoseconds delay) {
    ++timing_;
    auto timer = base::Timer::create();
    timer.setAfter(delay);
    (void)co_await base::Awaitable(executor_, timer.handle());
    --timing_;
    waiters_.notify();
  }

  base::Executor &executor_;
  base::Waiters waiters_;
  unsigned timing_ = 0;
};
} // namespace desktop::bluetooth

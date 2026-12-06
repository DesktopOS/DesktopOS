/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Helpers shared by the Intel audio driver's parts
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <algorithm>
#include <base/async.h>
#include <base/executor.h>
#include <base/timer.h>
#include <base/waiters.h>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <stdexcept>

namespace desktop::intelaudio {
// Microseconds on the monotonic clock.
inline uint64_t now() {
  timespec time{};
  clock_gettime(CLOCK_MONOTONIC, &time);
  return uint64_t(time.tv_sec) * 1000000 + time.tv_nsec / 1000;
}

// The driver's parts fail by throwing, as drivers/hda does; binding and each audio call catch it.
inline void require(bool condition, const char *reason) {
  if (!condition)
    throw std::runtime_error(reason);
}

// Waits at least `microseconds`, letting the timer run late by a tenth of that, at least 5 us, so
// the many short waits of a firmware download can share wakeups.
inline base::Async<bool> sleep(base::Executor &executor, uint64_t microseconds) {
  auto timer = base::Timer::create();
  timer.setAfter(std::chrono::microseconds(microseconds),
                 std::chrono::microseconds(std::max<uint64_t>(microseconds / 10, 5)));
  co_return co_await base::Awaitable(executor, timer.handle()) == SystemCallError::kSuccess;
}

// Waits `microseconds`, failing if the timer does.
inline base::Async<bool> delay(base::Executor &executor, uint64_t microseconds) {
  require(co_await sleep(executor, microseconds), "a timer failed");
  co_return true;
}

// Coroutines that wait, each with a time limit, for conditions an interrupt changes; whoever
// handles the interrupt calls notify. One timer serves every wait: a waiter sets it for its own
// deadline unless an earlier one is set, and every waiter checks again on each notify and each
// expiry.
class Events {
public:
  explicit Events(base::Executor &executor)
      : executor_(executor), waiters_(executor), timer_(base::Timer::create()) {}
  Events(const Events &) = delete;
  Events &operator=(const Events &) = delete;

  void notify() { waiters_.notify(); }

  // Whether `done` came to hold within `timeout` microseconds.
  template <typename Done> base::Async<bool> wait(uint64_t timeout, Done done) {
    auto deadline = now() + timeout;
    while (!done()) {
      if (now() >= deadline)
        co_return false;
      arm(deadline);
      co_await waiters_;
    }
    co_return true;
  }

private:
  void arm(uint64_t deadline) {
    auto at = now();
    if (alarm_ > at && alarm_ <= deadline)
      return;
    alarm_ = deadline;
    timer_.setAfter(std::chrono::microseconds(deadline - at));
    if (!watching_) {
      watching_ = true;
      executor_.spawn(watch());
    }
  }
  // Setting the timer again while this waits moves the expiry it waits for.
  base::Task watch() {
    co_await base::Awaitable(executor_, timer_.handle());
    watching_ = false;
    waiters_.notify();
  }

  base::Executor &executor_;
  base::Waiters waiters_;
  base::Timer timer_;
  uint64_t alarm_ = 0;
  bool watching_ = false;
};
} // namespace desktop::intelaudio

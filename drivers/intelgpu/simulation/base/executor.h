/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Simulated executor for host tests
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <algorithm>
#include <base/clock.h>
#include <base/readylink.h>
#include <coroutine>
#include <deque>
#include <exception>
#include <functional>
#include <map>
#include <memory>
#include <utility>
#include <vector>

// Stands in for the base library's executor on the build machine: coroutines run one at a time, and
// where none can, the clock moves on to the next timer.
namespace desktop::base {

enum class SystemCallError { kSuccess };

struct Task {
  struct promise_type {
    Task get_return_object() {
      return Task{std::coroutine_handle<promise_type>::from_promise(*this)};
    }
    std::suspend_always initial_suspend() const noexcept { return {}; }
    std::suspend_never final_suspend() const noexcept { return {}; }
    void return_void() const noexcept {}
    void unhandled_exception() const noexcept { std::terminate(); }
  };

  std::coroutine_handle<promise_type> handle;
};

// What a timer's handle names: when it goes off, and what waits for it.
struct TimerState {
  MonotonicClock::time_point deadline = MonotonicClock::time_point::max();
  std::coroutine_handle<> waiter;
};

class Executor {
public:
  void ready(std::coroutine_handle<> handle) { queue_.push_back(handle); }
  void spawn(Task task) { ready(task.handle); }
  void watch(const std::shared_ptr<TimerState> &timer) { timers_.push_back(timer); }

  // Runs until `done` says so, or nothing is left that could. True if it was done.
  bool run(const std::function<bool()> &done) {
    while (!done()) {
      if (queue_.empty() && !wakeNext()) {
        return false;
      }
      while (!queue_.empty() && !done()) {
        auto next = queue_.front();
        queue_.pop_front();
        next.resume();
        if (afterEach) {
          afterEach();
        }
      }
    }
    return true;
  }

  // Lets `time` pass, running what it wakes.
  void pass(MonotonicClock::duration time) {
    auto until = MonotonicClock::peek() + time;
    limit_ = until;
    run([&] { return queue_.empty() && (nextDeadline() > until); });
    limit_ = MonotonicClock::time_point::max();
    if (MonotonicClock::peek() < until) {
      MonotonicClock::advance(until - MonotonicClock::peek());
    }
    if (afterEach) {
      afterEach();
    }
  }

  // Runs after each coroutine step and each time the clock moves: where a simulated device raises
  // its interrupts. And when the device next does something of its own, where it says so, which
  // the clock does not pass over.
  std::function<void()> afterEach;
  std::function<MonotonicClock::time_point()> nextEvent;

private:
  MonotonicClock::time_point nextDeadline() {
    auto next = MonotonicClock::time_point::max();
    for (const auto &timer : timers_) {
      if (timer->waiter && (timer->deadline < next)) {
        next = timer->deadline;
      }
    }
    return next;
  }

  bool wakeNext() {
    auto next = nextDeadline();
    if (next == MonotonicClock::time_point::max()) {
      return false;
    }
    if (nextEvent) {
      next = std::min(next, nextEvent());
    }
    if (next > limit_) {
      return false;
    }
    if (next > MonotonicClock::peek()) {
      MonotonicClock::advance(next - MonotonicClock::peek());
    }
    if (afterEach) {
      afterEach();
    }
    for (auto &timer : timers_) {
      if (timer->waiter && (timer->deadline <= MonotonicClock::peek())) {
        ready(std::exchange(timer->waiter, nullptr));
      }
    }
    std::erase_if(timers_, [](const auto &timer) { return !timer->waiter; });
    return true;
  }

  std::deque<std::coroutine_handle<>> queue_;
  std::vector<std::shared_ptr<TimerState>> timers_;
  MonotonicClock::time_point limit_ = MonotonicClock::time_point::max();
};

// Waits for a timer.
class Awaitable {
public:
  Awaitable(Executor &executor, std::shared_ptr<TimerState> timer)
      : executor_(executor), timer_(std::move(timer)) {}

  bool await_ready() const noexcept { return timer_->deadline <= MonotonicClock::peek(); }
  void await_suspend(std::coroutine_handle<> waiter) {
    timer_->waiter = waiter;
    executor_.watch(timer_);
  }
  SystemCallError await_resume() const noexcept { return SystemCallError::kSuccess; }

private:
  Executor &executor_;
  std::shared_ptr<TimerState> timer_;
};

class AsyncMutex {
public:
  class Guard {
  public:
    explicit Guard(AsyncMutex *mutex) : mutex_(mutex) {}
    Guard(const Guard &) = delete;
    Guard &operator=(const Guard &) = delete;
    Guard(Guard &&other) noexcept : mutex_(std::exchange(other.mutex_, nullptr)) {}
    ~Guard() {
      if (mutex_) {
        mutex_->unlock();
      }
    }

  private:
    AsyncMutex *mutex_;
  };

  class Awaiter {
  public:
    explicit Awaiter(AsyncMutex &mutex) : mutex_(mutex) {}
    bool await_ready() { return !std::exchange(mutex_.locked_, true); }
    void await_suspend(std::coroutine_handle<> waiter) { mutex_.waiters_.push_back(waiter); }
    Guard await_resume() { return Guard(&mutex_); }

  private:
    AsyncMutex &mutex_;
  };

  explicit AsyncMutex(Executor &executor) : executor_(executor) {}
  Awaiter lock() { return Awaiter(*this); }

private:
  void unlock() {
    if (waiters_.empty()) {
      locked_ = false;
      return;
    }
    executor_.ready(waiters_.front());
    waiters_.pop_front();
  }

  Executor &executor_;
  bool locked_ = false;
  std::deque<std::coroutine_handle<>> waiters_;
};
} // namespace desktop::base

namespace desktop {
using base::SystemCallError;
}

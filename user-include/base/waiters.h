/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Coroutines waiting for one kind of change
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/executor.h>
#include <coroutine>
#include <utility>
#include <vector>

namespace desktop::base {

// Coroutines waiting for one kind of change on one executor, awaited directly and woken all at
// once by notify. A woken coroutine rechecks its condition, so the usual shape is
// `while (!condition) co_await waiters;`. The executor is single-threaded, so nothing changes
// between the check and the suspension.
class Waiters {
public:
  explicit Waiters(Executor &executor) : executor_(executor) {}
  Waiters(const Waiters &) = delete;
  Waiters &operator=(const Waiters &) = delete;

  bool await_ready() const noexcept { return false; }
  void await_suspend(std::coroutine_handle<> waiter) { waiting_.push_back(waiter); }
  void await_resume() const noexcept {}

  // Queues every coroutine waiting now. One that waits again while this runs waits for the next
  // notify.
  void notify() {
    // Taken first: ready() may resume inline and register another wait.
    auto pending = std::exchange(waiting_, {});
    for (auto waiter : pending) {
      executor_.ready(waiter);
    }
  }

private:
  Executor &executor_;
  std::vector<std::coroutine_handle<>> waiting_;
};
} // namespace desktop::base

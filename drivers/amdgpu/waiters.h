/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   AMD GPU driver: waiting on a condition
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <base/executor.h>
#include <coroutine>
#include <vector>

namespace desktop::amdgpu {

// Coroutines waiting for a condition this process changes, woken together to recheck it. The
// executor is single-threaded, so nothing changes between the check and the suspension.
class Waiters {
public:
  struct Awaiter {
    Waiters &waiters;
    bool await_ready() const noexcept { return false; }
    void await_suspend(std::coroutine_handle<> handle) { waiters.handles_.push_back(handle); }
    void await_resume() const noexcept {}
  };

  Awaiter wait() { return Awaiter{*this}; }

  void wake(base::Executor &executor) {
    auto woken = std::move(handles_);
    handles_.clear();
    for (auto handle : woken) {
      executor.ready(handle);
    }
  }

private:
  std::vector<std::coroutine_handle<>> handles_;
};
} // namespace desktop::amdgpu

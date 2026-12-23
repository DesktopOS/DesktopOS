/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Sapphire's callbacks, awaited
 *   Desktop Drivers
 **********************************************************/
#pragma once

#include <base/async.h>
#include <base/executor.h>
#include <base/waiters.h>
#include <optional>
#include <utility>

namespace desktop::bluetooth {
// Sapphire answers through callbacks, which run on the driver's executor (dispatcher.h); this lets
// a coroutine wait for one. Held by a shared pointer the callback also holds, since Sapphire may
// call it after the waiting coroutine has gone, or before it starts waiting.
template <typename T> class Answer {
public:
  explicit Answer(base::Executor &executor) : ready_(executor) {}

  void set(T value) {
    value_.emplace(std::move(value));
    ready_.notify();
  }

  // Sets it unless something already has, for a value standing in for an answer that did not come.
  // False if something had.
  bool offer(T value) {
    if (value_) {
      return false;
    }
    set(std::move(value));
    return true;
  }

  base::Async<T> wait() {
    while (!value_) {
      co_await ready_;
    }
    co_return std::move(*value_);
  }

private:
  std::optional<T> value_;
  base::Waiters ready_;
};
} // namespace desktop::bluetooth

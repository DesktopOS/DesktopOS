/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Waits on the display engine
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "registers.h"

#include <base/async.h>
#include <base/clock.h>
#include <base/executor.h>
#include <base/timer.h>
#include <chrono>
#include <cstdint>

// The waits of the display's sequences long enough for other work to run meanwhile. Shorter ones
// spin (Mmio::spin).
namespace desktop::intel_gpu {

// Sleeps for `time`. Always true, as coroutines here return a value.
inline base::Async<bool> sleepFor(base::Executor &executor, std::chrono::microseconds time) {
  if (time.count() > 0) {
    auto timer = base::Timer::create();
    timer.setAfter(time);
    (void)co_await base::Awaitable(executor, timer.handle());
  }
  co_return true;
}

// Polls until the register's `mask` reads `value`, every `period` up to `limit`. True if it did.
inline base::Async<bool> pollFor(base::Executor &executor, const Mmio &mmio, uint32_t offset,
                                 uint32_t mask, uint32_t value, std::chrono::microseconds limit,
                                 std::chrono::microseconds period) {
  auto deadline = base::MonotonicClock::now() + limit;
  while ((mmio.read(offset) & mask) != value) {
    if (base::MonotonicClock::now() >= deadline) {
      co_return false;
    }
    co_await sleepFor(executor, period);
  }
  co_return true;
}
} // namespace desktop::intel_gpu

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
} // namespace desktop::intelaudio

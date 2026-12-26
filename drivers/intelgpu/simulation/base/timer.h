/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Simulated timers for host tests
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <base/executor.h>

namespace desktop::base {

class Timer {
public:
  static Timer create() {
    Timer timer;
    timer.state_ = std::make_shared<TimerState>();
    return timer;
  }

  void setAfter(std::chrono::nanoseconds delay) const {
    state_->deadline = MonotonicClock::peek() + delay;
  }
  bool cancel() const {
    state_->deadline = MonotonicClock::time_point::max();
    return true;
  }
  std::shared_ptr<TimerState> handle() const { return state_; }

private:
  std::shared_ptr<TimerState> state_;
};
} // namespace desktop::base

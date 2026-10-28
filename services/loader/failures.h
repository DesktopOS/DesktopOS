/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Service failure accounting
 *   Desktop Loader
 **********************************************************/
#pragma once
#include <algorithm>
#include <chrono>
#include <cstddef>
#include <deque>

namespace desktop::loader {

// One service's recent failures, which decide whether the Loader starts it again and how long a
// boot service waits first. A failure is the service ending with a nonzero code, other than by the
// Loader ending it. See library/loader.md#when-a-service-ends.
//
// Times are readings of the monotonic clock, passed in so this can be tested on the build machine.
class Failures {
public:
  // kLimit failures within kWindow and the service is given up on until the machine restarts.
  static constexpr size_t kLimit = 5;
  static constexpr std::chrono::nanoseconds kWindow = std::chrono::seconds(60);

  // How long a boot service waits after its first failure in the window, doubled for each since,
  // so a service that fails as it starts is not restarted in a tight loop before it is given up on.
  static constexpr std::chrono::nanoseconds kFirstDelay = std::chrono::seconds(1);

  // Records a failure at `now`. Returns whether the service may be started again, which once it is
  // given up on it never is.
  bool record(std::chrono::nanoseconds now) {
    while (!recent_.empty() && (now - recent_.front() >= kWindow)) {
      recent_.pop_front();
    }

    recent_.push_back(now);
    givenUp_ = givenUp_ || (recent_.size() >= kLimit);
    return !givenUp_;
  }

  // How long a boot service waits before it is started again after the last failure recorded.
  std::chrono::nanoseconds delay() const {
    auto doublings = recent_.empty() ? 0 : std::min<size_t>(recent_.size() - 1, kLimit);
    return kFirstDelay * (size_t{1} << doublings);
  }

  bool givenUp() const { return givenUp_; }

private:
  std::deque<std::chrono::nanoseconds> recent_;
  bool givenUp_ = false;
};

} // namespace desktop::loader

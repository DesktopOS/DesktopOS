/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Windows brought forward by their programs
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace desktop::compositor {

// Which programs may bring one of their windows forward with Window.activate (see
// services/windows.md, Activation). A program may do it once, within kLifetime of being allowed,
// which the Open service does as it gives a running single instance an opening: a person asked for
// that application, so one of its windows coming forward is what they expect, where a program
// raising itself unasked is not.
//
// Pure policy, like TrustedInput: times are microseconds on the monotonic clock, passed in by the
// caller, and programs are their Loader sessions.
class Activations {
public:
  static constexpr uint64_t kLifetime = 10'000'000;

  // At most this many are held; allowing another forgets the oldest.
  static constexpr size_t kMaximum = 64;

  // `session` may activate one window until `now` + kLifetime, replacing what it was allowed
  // before.
  void allow(uint64_t session, uint64_t now) {
    std::erase_if(allowed_, [&](const Allowed &allowed) {
      return (allowed.session == session) || (allowed.until <= now);
    });
    if (allowed_.size() >= kMaximum) {
      allowed_.erase(allowed_.begin());
    }
    allowed_.push_back({session, now + kLifetime});
  }

  // Whether `session` may activate a window at `now`, which uses what it was allowed.
  bool take(uint64_t session, uint64_t now) {
    auto found = std::ranges::find_if(
        allowed_, [&](const Allowed &allowed) { return allowed.session == session; });
    if (found == allowed_.end()) {
      return false;
    }
    auto fresh = now < found->until;
    allowed_.erase(found);
    return fresh;
  }

private:
  struct Allowed {
    uint64_t session;
    uint64_t until;
  };

  // In the order they were allowed.
  std::vector<Allowed> allowed_;
};
} // namespace desktop::compositor

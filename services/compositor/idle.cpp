/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   When the screen goes dark
 *   Desktop Core Program
 **********************************************************/
#include "idle.h"

#include <algorithm>

namespace desktop::compositor {
namespace {
constexpr uint8_t kRelease = 0;
constexpr uint8_t kPress = 1;
} // namespace

bool Idle::touch(uint64_t now) {
  last_ = now;
  waking_ = blank_ || lidClosed_;
  blank_ = lidClosed_;
  return waking_ && !lidClosed_;
}

bool Idle::light(uint64_t now) {
  last_ = now;
  if (!blank_ || lidClosed_) {
    return false;
  }
  blank_ = false;
  return true;
}

bool Idle::hold(bool held, uint64_t now) {
  if (held_ == held) {
    return false;
  }
  held_ = held;
  if (!held) {
    last_ = now;
  }
  return true;
}

bool Idle::lid(bool open, uint64_t now) {
  if (lidClosed_ == !open) {
    return false;
  }
  lidClosed_ = !open;
  auto wasBlank = blank_;
  blank_ = lidClosed_;
  waking_ = false;
  if (open) {
    last_ = now;
  }
  return wasBlank != blank_;
}

bool Idle::pass(std::vector<uint16_t> &held, uint16_t code, uint8_t action) {
  auto found = std::find(held.begin(), held.end(), code);
  if (found != held.end()) {
    if (action == kRelease) {
      held.erase(found);
    }
    return false;
  }

  if (waking_ && action == kPress) {
    held.push_back(code);
    return false;
  }

  return true;
}

uint64_t Idle::timeout() const {
  if (locked_ && lockedTimeout_ && (!timeout_ || (lockedTimeout_ < timeout_))) {
    return lockedTimeout_;
  }
  return timeout_;
}

std::optional<uint64_t> Idle::deadline() const {
  auto after = timeout();
  if (blank_ || lidClosed_ || held_ || !after) {
    return std::nullopt;
  }
  return std::max(last_, lockedAt_) + after;
}

bool Idle::dimmed(uint64_t now) const {
  auto blanks = deadline();
  return blanks && (now >= *blanks - std::min(kDimAhead, timeout() / 4));
}

std::optional<uint64_t> Idle::due(uint64_t now) const {
  auto blanks = deadline();
  if (!blanks || dimmed(now)) {
    return blanks;
  }
  return *blanks - std::min(kDimAhead, timeout() / 4);
}

bool Idle::expire(uint64_t now) {
  auto due = deadline();
  if (!due || now < *due) {
    return false;
  }

  blank_ = true;
  return true;
}
} // namespace desktop::compositor

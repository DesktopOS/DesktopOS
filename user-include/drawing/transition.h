/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Values that ease from one to another
 *   Desktop Drawing Library
 **********************************************************/
#pragma once
#include <algorithm>
#include <cstdint>
#include <optional>

namespace desktop::drawing {

// How far an ease that takes `duration` has come at `now`, from 0 to 1: a cubic ease-out, which
// covers most of the way at once and settles. One not started starts at `now`. Times are
// microseconds on the monotonic clock.
inline float eased(uint64_t now, std::optional<uint64_t> &start, uint64_t duration) {
  if (!start) {
    start = now;
  }
  auto elapsed = now >= *start ? now - *start : 0;
  auto left = 1 - std::min(1.0f, static_cast<float>(elapsed) / static_cast<float>(duration));
  return 1 - left * left * left;
}

// A value that eases to its target. Changing the target part way goes on from where the value is,
// so it never jumps. Arithmetic only: whoever holds one samples it with the time before drawing
// from it, for as long as it is moving().
struct Transition {
  float value = 0, from = 0, target = 0;
  // When it began, or nothing at rest, or for one that begins when it is first sampled.
  std::optional<uint64_t> start;
  uint64_t duration = 0;

  bool moving() const { return value != target; }

  // Puts it at `next` at once.
  void set(float next) {
    value = from = target = next;
    start.reset();
  }

  // Eases to `next` over `span` from where it is at `now`. One already on its way there goes on.
  void to(float next, uint64_t now, uint64_t span) {
    if (target == next) {
      return;
    }
    sample(now);
    from = value;
    target = next;
    duration = span;
    start = value == target ? std::nullopt : std::optional(now);
  }

  void sample(uint64_t now) {
    if (value == target) {
      return;
    }
    auto t = eased(now, start, duration);
    value = from + (target - from) * t;
    if (t == 1) {
      set(target);
    }
  }
};
} // namespace desktop::drawing

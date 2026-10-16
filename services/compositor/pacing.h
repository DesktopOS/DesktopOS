/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   When a GPU pass starts
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <cstdint>

namespace desktop::compositor {

// When a GPU pass starts, so that everything damaged during a refresh is drawn by one pass shortly
// before the screen next latches an image. A pass started as soon as anything was damaged would
// queue a present for each pointer report or commit, and a commit behind two queued presents is
// answered two or three refreshes later. See services/windows.md, Backends.
//
// Refreshes are predicted from when the last present reached the screen, since the display reports
// no refresh rate. Times are microseconds on the monotonic clock. Arithmetic only, so it is tested
// on the build machine.
class Pacing {
public:
  // The laptop's panel measured 60.1 Hz by its flips; a period slightly long drifts later only
  // within kTrusted.
  static constexpr uint64_t kPeriod = 16'667;

  // How long before a refresh a pass starts: its recording, the GPU's drawing and the flip must
  // all fit. A whole-screen pass recorded in 1.1 ms and drew in 2.2 ms on the laptop.
  static constexpr uint64_t kMargin = 6'000;

  // How long after a present was shown its time still predicts refreshes. Past it, a pass starts
  // at once, and its own present gives the next prediction.
  static constexpr uint64_t kTrusted = 250'000;

  // A present reached the screen at `at`.
  void shown(uint64_t at) { shownAt_ = at; }

  // Forgets when anything was shown, as when presenting ends.
  void clear() { shownAt_ = 0; }

  // When a pass for damage that arrived at `now` should start: kMargin before the first predicted
  // refresh it can still make, or `now` with nothing to predict from.
  uint64_t start(uint64_t now) const {
    if (!shownAt_ || now < shownAt_ || now - shownAt_ > kTrusted) {
      return now;
    }
    auto refreshes = (now - shownAt_ + kMargin + kPeriod - 1) / kPeriod;
    return shownAt_ + refreshes * kPeriod - kMargin;
  }

private:
  uint64_t shownAt_ = 0;
};
} // namespace desktop::compositor

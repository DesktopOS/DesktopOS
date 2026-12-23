/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#pragma once

#include <algorithm>
#include <cstdint>

namespace desktop::ui::files::previewer {
// Where in a recording the sound being heard is, which a film's pictures are timed by, from what
// the audio service has taken and how long it says that takes to be heard, which through Bluetooth
// headphones is some tenths of a second. Times are in microseconds.
class SoundClock {
public:
  // What is heard next is at `position`, with nothing before it on its way: playing starts there,
  // from silence or after a seek.
  void start(int64_t position) { from_ = taken_ = position; }

  // At `now`, the service had taken everything up to `position`, the last of which is heard
  // `latency` later.
  void took(int64_t position, int64_t latency, int64_t now) {
    taken_ = position;
    heardAt_ = now + latency;
  }

  // Nothing past what the service took is heard, so a stalled service holds the clock.
  int64_t position(int64_t now) const {
    if (taken_ == from_) {
      return from_;
    }
    return std::max(from_, taken_ - std::max<int64_t>(0, heardAt_ - now));
  }

private:
  int64_t from_ = 0, taken_ = 0, heardAt_ = 0;
};
} // namespace desktop::ui::files::previewer

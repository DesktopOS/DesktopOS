/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   When composition goes back to the GPU
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace desktop::compositor {

// When the compositor tries composing on the GPU again after falling back to the CPU. A fallback
// usually means the GPU driver reset the GPU and lost the compositor's context with it, after which
// a new context works. See services/windows.md, Backends.
//
// The first attempt waits long enough for the driver to notice a hang and reset, and later ones
// back off; after the last, the compositor stays on the CPU. A fallback soon after returning goes
// on from the delay after the one that brought it back, rather than starting over, since the GPU
// may fail at what the compositor draws; the compositor is not told whose work hung the GPU. So a
// GPU that the compositor's own drawing hangs is tried a few times, further apart, before the
// compositor stays on the CPU, and the driver stops serving a GPU it resets four times in a minute.
//
// Times are microseconds on the monotonic clock. Arithmetic only, so it is tested on the build
// machine.
class Recovery {
public:
  // How long after a fallback each attempt waits, measured from the fallback or the last attempt.
  // The driver resets a ring that has finished nothing for 2 s, and the reset takes about another
  // second.
  static constexpr std::array<uint64_t, 4> kDelays = {3'000'000, 10'000'000, 30'000'000,
                                                      60'000'000};

  // How long after returning to the GPU a fallback goes on backing off rather than starting over.
  static constexpr uint64_t kTrial = 60'000'000;

  // How long an attempt is put off when the compositor cannot make one yet, as while the display
  // is dark.
  static constexpr uint64_t kPostponed = 1'000'000;

  // Composition fell back to the CPU at `now`. False if the GPU is not to be tried again.
  bool fellBack(uint64_t now) {
    if (abandoned_) {
      return false;
    }
    if (returned_ && (now - *returned_ < kTrial)) {
      return failed(now);
    }
    attempts_ = 0;
    due_ = now + kDelays[0];
    return true;
  }

  // When the next attempt is due, or nothing if none is.
  std::optional<uint64_t> due() const { return due_; }

  // An attempt at `now` did not bring the GPU back. False if that was the last.
  bool failed(uint64_t now) {
    if (++attempts_ >= kDelays.size()) {
      abandoned_ = true;
      due_.reset();
      return false;
    }
    due_ = now + kDelays[attempts_];
    return true;
  }

  // The attempt due could not be made at `now`; it is made later, and not counted.
  void postpone(uint64_t now) {
    if (due_) {
      due_ = now + kPostponed;
    }
  }

  // An attempt at `now` brought the GPU back.
  void returned(uint64_t now) {
    returned_ = now;
    due_.reset();
  }

  // Whether the GPU did not come back at the last attempt, or will not be tried again, rather than
  // the fallback being one the next attempt may well end.
  bool failing() const { return abandoned_ || (due_ && attempts_); }

  // Whether the GPU will not be tried again.
  bool abandoned() const { return abandoned_; }

private:
  std::optional<uint64_t> due_;
  std::optional<uint64_t> returned_;
  size_t attempts_ = 0;
  bool abandoned_ = false;
};
} // namespace desktop::compositor

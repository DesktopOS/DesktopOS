/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What cut sound short
 **********************************************************/
#pragma once
#include <cstdint>
#include <optional>
#include <utility>

namespace desktop::audio {

// Whether a stream ran out of input while it played. One that gives more soon after running out was
// late with it, and what it played was cut short; one that does not had ended or was paused. See
// services/audio.md#interruptions. Times are in microseconds on the monotonic clock.
class Supply {
public:
  // How soon after running out more input means the stream was late with it.
  static constexpr uint64_t kSoon = 250'000;

  // A period was mixed at `now`, which the stream had input for the whole of, or not.
  void mixed(bool whole, uint64_t now) {
    if (playing_ && !whole) {
      playing_ = false;
      ranOutAt_ = now;
    }
  }
  // Input came at `now`. How long the stream had been without any, if it was late, or else 0.
  uint64_t given(uint64_t now) {
    auto without = playing_ || !ranOutAt_ ? 0 : now - ranOutAt_;
    playing_ = true;
    ranOutAt_ = 0;
    return without <= kSoon ? without : 0;
  }
  // The stream says it has no more for now.
  void ended() {
    playing_ = false;
    ranOutAt_ = 0;
  }

private:
  bool playing_ = false;
  uint64_t ranOutAt_ = 0;
};

// Counts interruptions of one kind, and says when to log them: the first at once, and those that
// follow it closely together.
class Interruptions {
public:
  static constexpr uint64_t kApart = 10'000'000;

  // One of `duration` microseconds at `now`. How many there have been since the last line, if
  // another is due, or else 0.
  uint64_t add(uint64_t duration, uint64_t now) {
    ++count_;
    duration_ += duration;
    ++unsaid_;
    if (saidAt_ && now - *saidAt_ < kApart) {
      return 0;
    }
    saidAt_ = now;
    return std::exchange(unsaid_, 0);
  }
  // All there have been, and how long they lasted together.
  uint64_t count() const { return count_; }
  uint64_t duration() const { return duration_; }

private:
  uint64_t count_ = 0, duration_ = 0, unsaid_ = 0;
  std::optional<uint64_t> saidAt_;
};
} // namespace desktop::audio

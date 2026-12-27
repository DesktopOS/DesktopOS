/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   HDA cyclic stream accounting
 **********************************************************/
#pragma once
#include <algorithm>
#include <array>
#include <cstdint>

namespace desktop::hda {
// HDA cycles through a fixed BDL. Software associates each period with at most one submission,
// clears consumed periods to silence, and writes at least two periods ahead of the link position.
// Call advance before append while running. A modulo position cannot tell whole wraps from no
// progress, so advance also takes the bytes the wall clock says played since the last
// observation: from half the ring on, the movement is the one nearest that. A position of the
// ring's whole length, which AMD's HDMI controller reports as it wraps, is its start, as Linux's
// azx_get_position takes it. A recording's periods have no submissions, and complete alike.
class Ring {
public:
  static constexpr unsigned kPeriods = 16;
  void reset(uint32_t periodBytes) {
    bytes_ = periodBytes;
    position_ = 0;
    total_ = completed_ = next_ = 0;
    late_ = 0;
    slots_.fill(-1);
  }
  template <typename Complete>
  bool advance(uint32_t position, uint64_t elapsed, Complete complete) {
    const auto length = bytes_ * kPeriods;
    if (!bytes_ || position > length)
      return false;
    position %= length;
    uint64_t moved = (position + length - position_) % length;
    if (elapsed >= length / 2 && elapsed > moved)
      moved += (elapsed - moved + length / 2) / length * length;
    total_ += moved;
    position_ = position;
    const auto end = total_ / bytes_;
    while (completed_ < end) {
      auto index = static_cast<unsigned>(completed_++ % kPeriods);
      complete(index, slots_[index]);
      slots_[index] = -1;
    }
    return true;
  }
  int append(int slot, bool running) {
    auto period = std::max(next_, completed_ + (running ? 2 : 0));
    if (period >= completed_ + kPeriods)
      return -1;
    auto index = static_cast<unsigned>(period % kPeriods);
    if (slots_[index] != -1)
      return -1;
    slots_[index] = slot;
    late_ = next_ ? static_cast<uint32_t>(period - next_) : 0;
    next_ = period + 1;
    return static_cast<int>(index);
  }
  // The bytes the link has moved, and the periods complete, since reset.
  uint64_t total() const { return total_; }
  uint64_t completed() const { return completed_; }
  // The frames of silence between the last submission and the one before it, which it came too late
  // to follow.
  uint32_t lateFrames() const { return late_ * bytes_ / 4; }
  uint32_t latencyFrames() const {
    return next_ * bytes_ > total_ ? static_cast<uint32_t>((next_ * bytes_ - total_) / 4) : 0;
  }

private:
  uint32_t bytes_ = 0, position_ = 0, late_ = 0;
  uint64_t total_ = 0, completed_ = 0, next_ = 0;
  std::array<int, kPeriods> slots_{};
};
} // namespace desktop::hda

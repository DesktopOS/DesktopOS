/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   HDA cyclic stream accounting
 **********************************************************/
#pragma once
#include <cstdint>

namespace desktop::hda {
// How far a stream has moved through memory it goes around for as long as it runs, counted in
// periods. A modulo position cannot tell whole wraps from no progress, so advance also takes the
// bytes the wall clock says went by since the last observation: from half the ring on, the movement
// is the one nearest that. A position of the ring's whole length, which AMD's HDMI controller
// reports as it wraps, is its start, as Linux's azx_get_position takes it.
class Ring {
public:
  void reset(uint32_t periodBytes, uint32_t periods) {
    bytes_ = periodBytes;
    periods_ = periods;
    position_ = 0;
    total_ = completed_ = 0;
  }
  // Calls `complete(index)` for each period passed, in order. False for a position outside the
  // ring.
  template <typename Complete>
  bool advance(uint32_t position, uint64_t elapsed, Complete complete) {
    const auto length = bytes_ * periods_;
    if (!length || position > length)
      return false;
    position %= length;
    uint64_t moved = (position + length - position_) % length;
    if (elapsed >= length / 2 && elapsed > moved)
      moved += (elapsed - moved + length / 2) / length * length;
    total_ += moved;
    position_ = position;
    const auto end = total_ / bytes_;
    while (completed_ < end)
      complete(static_cast<unsigned>(completed_++ % periods_));
    return true;
  }
  // The bytes the link has moved, and the periods complete, since reset.
  uint64_t total() const { return total_; }
  uint64_t completed() const { return completed_; }

private:
  uint32_t bytes_ = 0, periods_ = 0, position_ = 0;
  uint64_t total_ = 0, completed_ = 0;
};
} // namespace desktop::hda

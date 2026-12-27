/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   HDA cyclic recording accounting
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "ring.h"

#include <array>
#include <cstdint>

namespace desktop::hda {
// Which periods of a recording's ring are complete, from its stream's position and the
// controller's wall clock, and when each was taken. A period counts once the stream is past it by
// `kHeld`, the most its FIFO may not have written to memory yet. The caller looks at each
// interrupt, and from a timer, a millisecond later while `soon`, since no interrupt says that what
// was held has been written.
class Recording {
public:
  static constexpr uint32_t kFrameBytes = 4, kRate = 48000;
  // The periods in its ring.
  static constexpr uint32_t kPeriods = 16;
  static constexpr uint32_t kHeld = 32 * kFrameBytes;
  // The 24 MHz wall clock's ticks in a frame, and how long a stream may stand still.
  static constexpr uint32_t kTicksPerFrame = 500;
  static constexpr uint64_t kPatience = 500000;

  // A recording of periods of `periodBytes` starts, its ring empty, at `clock` on the controller's
  // clock and `now` on the monotonic one, in microseconds.
  void start(uint32_t periodBytes, uint32_t clock, uint64_t now) {
    periodBytes_ = periodBytes;
    observedClock_ = clock;
    progressedAt_ = now;
    settled_ = soon_ = false;
    ring_.reset(periodBytes, kPeriods);
  }
  uint32_t periodBytes() const { return periodBytes_; }
  // Whether a period waits only for what the FIFO holds.
  bool soon() const { return soon_; }

  // Calls `take(index, time, lost)` for each period completed since the last look: its place in the
  // ring, when its first frame was taken, and how many frames before it were lost because the look
  // came too late. Returns null, or why the recording cannot go on.
  template <typename Take>
  const char *look(uint32_t position, uint32_t clock, uint64_t now, Take take) {
    const auto length = periodBytes_ * kPeriods;
    if (position > length)
      return "its position is outside its ring";
    position %= length;
    if (!settled_ && position < kHeld) {
      position = 0;
    } else {
      settled_ = true;
      position = (position + length - kHeld) % length;
    }
    std::array<unsigned, kPeriods> periods;
    uint64_t count = 0;
    auto elapsed = static_cast<uint32_t>(clock - observedClock_);
    ring_.advance(position, uint64_t{elapsed} / kTicksPerFrame * kFrameBytes,
                  [&](unsigned index) { periods[count++ % periods.size()] = index; });
    observedClock_ = clock;
    // The stream may be writing the oldest of a whole ring again, so that one is lost with those
    // before it.
    auto lost = count > kPeriods - 1 ? count - (kPeriods - 1) : 0;
    for (auto each = lost; each < count; ++each) {
      auto begin = (ring_.completed() - (count - each)) * periodBytes_;
      auto age = (ring_.total() + kHeld - begin) / kFrameBytes * 1000000 / kRate;
      take(periods[each % periods.size()], now - age,
           each == lost ? lost * periodBytes_ / kFrameBytes : 0);
    }
    if (count)
      progressedAt_ = now;
    soon_ = ring_.total() % periodBytes_ >= periodBytes_ - kHeld;
    return now - progressedAt_ >= kPatience ? "its position stopped advancing" : nullptr;
  }

private:
  Ring ring_;
  uint32_t periodBytes_ = 0, observedClock_ = 0;
  uint64_t progressedAt_ = 0;
  // Whether the stream is past what its FIFO holds, before which its ring's end was never written.
  bool settled_ = false, soon_ = false;
};
} // namespace desktop::hda

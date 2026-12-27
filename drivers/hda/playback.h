/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   HDA cyclic playback accounting
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "ring.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <optional>
#include <utility>

namespace desktop::hda {
// The memory a playback stream goes around, and which of it each submission has. Submissions are
// whole periods of kPeriodFrames and follow each other. One that comes too late for that starts as
// near the stream as it may be written, after silence. Periods played are cleared, so what is not
// followed is followed by silence. Call look before submit while the stream runs.
class Playback {
public:
  static constexpr uint32_t kFrameBytes = 4, kPeriodFrames = 128;
  static constexpr uint32_t kPeriodBytes = kPeriodFrames * kFrameBytes;
  static constexpr uint32_t kBytes = 64 * 1024, kPeriods = kBytes / kPeriodBytes;

  // A stream starts at the beginning of `memory`, all of it silence, with a FIFO of `fifoBytes`,
  // which it may have read ahead of its position.
  void start(uint8_t *memory, uint32_t fifoBytes) {
    memory_ = memory;
    memset(memory_, 0, kBytes);
    ring_.reset(kPeriodBytes, kPeriods);
    slots_.fill(kNone);
    next_ = 0;
    late_ = 0;
    // The period being played, and those the FIFO can reach past its end.
    guard_ = 1 + std::clamp((fifoBytes + kPeriodBytes - 1) / kPeriodBytes, 1u, kFarthestFifo);
  }

  // How far ahead of the stream a submission has to come to follow the one before it.
  uint32_t reserveFrames() const { return guard_ * kPeriodFrames; }

  // Copies `frames` of `samples`, whole periods, to play after the last submission. `slot` is what
  // look completes it with. False if there is no room.
  bool submit(const uint8_t *samples, uint32_t frames, int slot, bool running) {
    auto count = frames / kPeriodFrames;
    auto first = std::max(next_, running ? ring_.completed() + guard_ : 0);
    if (!count || first + count > ring_.completed() + kPeriods)
      return false;
    late_ = next_ ? static_cast<uint32_t>(first - next_) * kPeriodFrames : 0;
    next_ = first + count;
    slots_[(next_ - 1) % kPeriods] = slot;
    for (uint32_t period = 0; period < count; ++period)
      memcpy(memory_ + (first + period) % kPeriods * kPeriodBytes, samples + period * kPeriodBytes,
             kPeriodBytes);
    return true;
  }
  // The silence before the last submission, which came too late to follow the one before it.
  uint32_t lateFrames() const { return late_; }

  // The stream was seen at `position`, `elapsed` bytes' time after it last was. Calls
  // `complete(slot)` for each submission it has passed. Returns whether it passed any period, or
  // nothing for a position outside the memory.
  template <typename Complete>
  std::optional<bool> look(uint32_t position, uint64_t elapsed, Complete complete) {
    auto before = ring_.completed();
    auto okay = ring_.advance(position, elapsed, [&](unsigned index) {
      memset(memory_ + index * kPeriodBytes, 0, kPeriodBytes);
      if (auto slot = std::exchange(slots_[index], kNone); slot != kNone)
        complete(slot);
    });
    return okay ? std::optional(ring_.completed() != before) : std::nullopt;
  }

  // The frames left to play until the next submission completes, or nothing without one.
  std::optional<uint32_t> untilComplete() const {
    for (auto period = ring_.completed(); period < next_; ++period) {
      if (slots_[period % kPeriods] != kNone)
        return static_cast<uint32_t>((period + 1) * kPeriodBytes - ring_.total()) / kFrameBytes;
    }
    return std::nullopt;
  }
  // The frames left to play through the last submission.
  uint32_t latencyFrames() const {
    auto end = next_ * kPeriodBytes;
    return end > ring_.total() ? static_cast<uint32_t>(end - ring_.total()) / kFrameBytes : 0;
  }
  uint64_t total() const { return ring_.total(); }

private:
  static constexpr int kNone = -1;
  // A controller that reports more than this many periods of FIFO is not believed.
  static constexpr uint32_t kFarthestFifo = 4;
  Ring ring_;
  uint8_t *memory_ = nullptr;
  // The submission that ends with each period.
  std::array<int, kPeriods> slots_{};
  // The periods submitted since the start, the silence between them included.
  uint64_t next_ = 0;
  uint32_t late_ = 0, guard_ = 2;
};
} // namespace desktop::hda

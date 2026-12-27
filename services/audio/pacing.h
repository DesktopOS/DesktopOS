/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   How far ahead of the output the service mixes
 **********************************************************/
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace desktop::audio {

// How much the service mixes at a time and how far ahead of the device it keeps, which decide how
// long sound takes to be heard, how often the machine wakes to mix, and how long the service may be
// held up before sound is cut short. Interactive streams get the least that is reliable while there
// are any, and otherwise there is time to spare. Only what is mixed next changes between the two,
// so the device plays on. See services/audio.md#latency.
class Pacing {
public:
  // What a session's device takes: submissions of whole periods, up to a buffer's frames, as many
  // at once as it has buffers, and none closer to being played than its reserve.
  struct Device {
    uint32_t rate = 0, periodFrames = 0, bufferFrames = 0, buffers = 0, reserveFrames = 0;
  };

  void begin(const Device &device) {
    device_ = device;
    extra_ = 0;
    relaxed_ = device.bufferFrames - device.bufferFrames % device.periodFrames;
    // 256 frames at 48 kHz.
    auto frames = static_cast<uint32_t>((uint64_t{device.rate} * 256 + 47999) / 48000);
    prompt_ = std::min(
        (frames + device.periodFrames - 1) / device.periodFrames * device.periodFrames, relaxed_);
  }

  // Whether any stream is interactive.
  void want(bool interactive) {
    if (!interactive)
      extra_ = 0;
    interactive_ = interactive;
  }

  // How many frames to mix at a time, now or for a kind of stream, for which it is never more.
  uint32_t period() const { return period(interactive_); }
  uint32_t period(bool interactive) const { return interactive ? prompt_ : relaxed_; }

  // How many frames to keep with the device.
  uint32_t ahead() const {
    return interactive_ ? device_.reserveFrames + (2 + extra_) * prompt_ : kRelaxed * relaxed_;
  }

  // How many frames to mix now, or 0, with `queued` in `count` submissions not yet played. The
  // service hears of the first one, of `first`, only as it ends, so what follows it has to be
  // enough. The last to end had `played` frames, or 0 before any has, and `mixed` were mixed since.
  uint32_t next(uint32_t queued, uint32_t first, size_t count, uint32_t played,
                uint32_t mixed) const {
    auto after = queued - first;
    if (count >= device_.buffers)
      return 0;
    if (interactive_)
      return after + prompt_ < ahead() ? prompt_ : 0;
    // A stream may have little more than a period ready, so a queue that is to be longer grows as
    // it plays: by twice what was played, a period at the most, in halves while they are too few.
    auto frames = relaxed_;
    if (played) {
      auto most = std::min(2 * played, relaxed_);
      frames = most - std::min(mixed, most);
      if (auto half = most / 2; count + 1 < std::min(kRelaxed, device_.buffers))
        frames =
            std::min(frames, std::max(half - half % device_.periodFrames, device_.periodFrames));
    }
    return after + frames <= ahead() - relaxed_ ? frames : 0;
  }

  // The device ran out of sound. An interactive stream keeps a period more from then on, up to what
  // others have.
  void late() {
    if (interactive_ && (ahead() + prompt_ <= kRelaxed * relaxed_))
      ++extra_;
  }

private:
  // The periods kept for playback.
  static constexpr uint32_t kRelaxed = 4;
  Device device_;
  uint32_t relaxed_ = 0, prompt_ = 0, extra_ = 0;
  bool interactive_ = false;
};
} // namespace desktop::audio

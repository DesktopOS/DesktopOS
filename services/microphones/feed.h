/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What one program hears of a microphone
 *   Desktop Microphone Service
 **********************************************************/
#pragma once
#include "../audio/mixer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

// Turns a device's periods, stereo S16 at its rate, into one program's, at the rate, channels and
// length it asked for. Tested on the build machine.
namespace desktop::microphones {

// The Q16 gain of a level from 0 to 100: silence at 0, unity at 50, and 18 dB more at 100, a cubic
// curve between them, since loudness is heard as a ratio.
inline uint32_t gainOfLevel(double level) {
  auto half = std::clamp(level, 0.0, 100.0) / 50;
  return static_cast<uint32_t>(std::lround(65536 * half * half * half));
}

class Feed {
public:
  // `rate`, `channels` and `frames` are the program's.
  Feed(uint32_t rate, uint32_t channels, uint32_t frames, uint32_t deviceRate)
      : rate_(rate), channels_(channels), frames_(frames), deviceRate_(deviceRate),
        source_(deviceRate, 2, rate), period_(size_t{frames} * channels) {}

  // The device's periods come at another rate from now on.
  void retarget(uint32_t deviceRate) {
    if (deviceRate != deviceRate_) {
      deviceRate_ = deviceRate;
      source_ = audio::Source(deviceRate, 2, rate_);
    }
  }

  // A device period of S16LE stereo, whose last frame was taken at `end` in microseconds, at the
  // Q16 `gain`. `take(samples, time)` is called with each of the program's periods it completes and
  // when the period's first frame was taken.
  template <typename Take>
  void add(std::span<const uint8_t> stereo, uint64_t end, uint32_t gain, Take take) {
    // The filter may hold the last few frames until the next period comes, so each is kept until
    // the one after it has been read.
    auto &held = held_[turn_ ^= 1];
    held.assign(stereo.begin(), stereo.end());
    source_.gain(gain);
    source_.enqueue({held.data(), static_cast<uint32_t>(held.size() / 4), turn_});
    auto count = source_.available();
    mixed_.assign(size_t{count} * 2, 0);
    source_.mix(mixed_);
    source_.completed.clear();
    for (uint32_t frame = 0; frame < count; ++frame) {
      auto left = mixed_[size_t{frame} * 2], right = mixed_[size_t{frame} * 2 + 1];
      if (channels_ == 1) {
        period_[filled_] = clamp((left + right) / 2);
      } else {
        period_[size_t{filled_} * 2] = clamp(left);
        period_[size_t{filled_} * 2 + 1] = clamp(right);
      }
      if (++filled_ == frames_) {
        filled_ = 0;
        auto since = (uint64_t{count - 1 - frame} + frames_) * 1'000'000 / rate_;
        take(std::span<const int16_t>(period_), end - std::min(end, since));
      }
    }
  }

private:
  static int16_t clamp(int64_t value) {
    return static_cast<int16_t>(std::clamp<int64_t>(value, -32768, 32767));
  }

  uint32_t rate_, channels_, frames_, deviceRate_;
  audio::Source source_;
  std::array<std::vector<uint8_t>, 2> held_;
  uint32_t turn_ = 0;
  std::vector<int64_t> mixed_;
  std::vector<int16_t> period_;
  uint32_t filled_ = 0;
};
} // namespace desktop::microphones

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 **********************************************************/
#include "mixer.h"
#include <algorithm>
#include <array>
#include <cassert>

namespace desktop::audio {
int32_t Source::sample(const Packet &packet, uint32_t frame, uint32_t channel) const {
  auto *bytes = packet.samples + (size_t{frame} * channels_ + (channels_ == 1 ? 0 : channel)) * 2;
  auto value = uint32_t(bytes[0]) | (uint32_t(bytes[1]) << 8u);
  return value >= 32768 ? static_cast<int32_t>(value) - 65536 : static_cast<int32_t>(value);
}
void Source::clear() {
  packets_.clear();
  completed.clear();
  cursor_ = 0;
  phase_ = 0;
}
void Source::mix(std::span<int64_t> stereo, uint32_t outputRate) {
  assert(outputRate);
  for (size_t frame = 0; frame < stereo.size() / 2 && !packets_.empty(); ++frame) {
    auto &packet = packets_.front();
    for (uint32_t channel = 0; channel < 2; ++channel) {
      auto first = sample(packet, cursor_, channel);
      auto second = first;
      if (cursor_ + 1 < packet.frames) {
        second = sample(packet, cursor_ + 1, channel);
      } else if (packets_.size() > 1) {
        second = sample(packets_[1], 0, channel);
      }
      auto interpolated =
          first + (int64_t(second - first) * static_cast<int64_t>(phase_)) / outputRate;
      stereo[frame * 2 + channel] += (interpolated * gain_) / 65536;
    }
    phase_ += rate_;
    while (phase_ >= outputRate && !packets_.empty()) {
      phase_ -= outputRate;
      if (++cursor_ == packets_.front().frames) {
        completed.push_back(packets_.front().buffer);
        packets_.pop_front();
        cursor_ = 0;
      }
    }
    // Starvation contributes silence. A later packet starts a new interpolation interval.
    if (packets_.empty()) {
      phase_ = 0;
    }
  }
}
void render(std::span<Source *> sources, std::span<uint8_t> stereo, uint32_t outputRate,
            uint32_t masterGain) {
  assert(stereo.size() % 4 == 0 && stereo.size() <= 4096);
  std::array<int64_t, 2048> accumulated{};
  auto samples = std::span(accumulated).first(stereo.size() / 2);
  for (auto *source : sources) {
    source->mix(samples, outputRate);
  }
  for (size_t sample = 0; sample < samples.size(); ++sample) {
    auto value = static_cast<uint16_t>(
        std::clamp<int64_t>((samples[sample] * masterGain) / 65536, -32768, 32767));
    stereo[sample * 2] = static_cast<uint8_t>(value);
    stereo[sample * 2 + 1] = static_cast<uint8_t>(uint32_t{value} >> 8u);
  }
}
} // namespace desktop::audio

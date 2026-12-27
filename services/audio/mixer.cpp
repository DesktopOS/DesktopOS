/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include "mixer.h"
#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <numbers>
#include <numeric>

namespace desktop::audio {
namespace {
constexpr uint32_t kMaxPhases = 256;
// Q24 leaves room for S16 convolution and rational phase interpolation in signed 64-bit arithmetic.
constexpr int64_t kCoefficientScale = int64_t{1} << 24;
} // namespace

Source::Source(uint32_t rate, uint32_t channels, uint32_t outputRate)
    : rate_(rate), channels_(channels), outputRate_(outputRate) {
  assert(rate >= 8000 && rate <= 192000 && outputRate >= 8000 && outputRate <= 192000);
  assert(channels == 1 || channels == 2);
  completed.reserve(8);
  if (rate == outputRate)
    return;
  // Blackman-windowed sinc: cutoff is 90% of the lower Nyquist frequency, with a
  // radius of 32 samples at the lower rate. Widen the input support when downsampling.
  auto ratio = std::min(1.0, double(outputRate) / rate);
  auto radius = static_cast<uint32_t>(std::ceil(32 / ratio));
  taps_ = 2 * radius + 1;
  // Use exact rational phases for common rate pairs, and bounded table interpolation otherwise.
  phases_ = std::min(kMaxPhases, outputRate / std::gcd(rate, outputRate));
  history_.resize(2 * taps_);
  coefficients_.resize((phases_ + 1) * taps_);
  std::vector<double> weights(taps_);
  for (size_t phase = 0; phase <= phases_; ++phase) {
    double sum = 0;
    for (size_t tap = 0; tap < taps_; ++tap) {
      auto distance = double(tap) + double(phase) / phases_ - radius;
      auto angle = std::numbers::pi * distance / radius;
      auto sincAngle = std::numbers::pi * .9 * ratio * distance;
      auto sinc = sincAngle == 0 ? 1 : std::sin(sincAngle) / sincAngle;
      auto window =
          std::abs(distance) > radius ? 0 : .42 + .5 * std::cos(angle) + .08 * std::cos(2 * angle);
      weights[tap] = .9 * ratio * sinc * window;
      sum += weights[tap];
    }
    int64_t quantizedSum = 0;
    for (size_t tap = 0; tap < taps_; ++tap) {
      auto coefficient = static_cast<int32_t>(std::llround(weights[tap] / sum * kCoefficientScale));
      coefficients_[phase * taps_ + tap] = coefficient;
      quantizedSum += coefficient;
    }
    // Every phase has exact unity DC gain, including after coefficient quantization.
    coefficients_[phase * taps_ + radius] += kCoefficientScale - quantizedSum;
  }
}
int32_t Source::sample(const Packet &packet, uint32_t frame, uint32_t channel) const {
  auto *bytes = packet.samples + (size_t{frame} * channels_ + (channels_ == 1 ? 0 : channel)) * 2;
  auto value = uint32_t(bytes[0]) | (uint32_t(bytes[1]) << 8u);
  return value >= 32768 ? static_cast<int32_t>(value) - 65536 : static_cast<int32_t>(value);
}
void Source::retarget(uint32_t outputRate) {
  if (outputRate == outputRate_)
    return;
  Source next(rate_, channels_, outputRate);
  next.packets_ = std::move(packets_);
  next.cursor_ = cursor_;
  next.gain_ = gain_;
  next.completed = std::move(completed);
  *this = std::move(next);
}
void Source::clear() {
  packets_.clear();
  completed.clear();
  cursor_ = 0;
  phase_ = 0;
  advance_ = 1;
  remaining_ = 0;
  head_ = 0;
  std::fill(history_.begin(), history_.end(), std::array<int32_t, 2>{});
}
std::array<int32_t, 2> Source::read(uint32_t frame) {
  auto &packet = packets_.front();
  std::array<int32_t, 2> value{sample(packet, cursor_, 0), sample(packet, cursor_, 1)};
  if (++cursor_ == packet.frames) {
    completed.push_back({packet.buffer, frame + 1});
    packets_.pop_front();
    cursor_ = 0;
  }
  return value;
}
void Source::push(uint32_t frame) {
  std::array<int32_t, 2> value{};
  if (!packets_.empty()) {
    value = read(frame);
    remaining_ = static_cast<uint32_t>(taps_);
  } else if (remaining_) {
    --remaining_;
  }
  if (!head_)
    head_ = taps_;
  --head_;
  history_[head_] = history_[head_ + taps_] = value;
}
uint32_t Source::available() const {
  uint64_t queued = 0;
  for (const auto &packet : packets_)
    queued += packet.frames;
  queued -= cursor_;
  if (!taps_ || !queued)
    return static_cast<uint32_t>(queued);
  // The first frame takes advance_ of the input, and the nth a further
  // (phase_ + (n - 1) * rate_) / outputRate_ in all.
  if (queued < advance_)
    return 0;
  auto spare = (queued - advance_ + 1) * outputRate_ - 1;
  return spare < phase_ ? 0 : static_cast<uint32_t>((spare - phase_) / rate_ + 1);
}
void Source::mix(std::span<int64_t> stereo) {
  sounded_ = false;
  for (size_t frame = 0; frame < stereo.size() / 2 && !empty(); ++frame) {
    if (!taps_) {
      auto value = read(static_cast<uint32_t>(frame));
      for (size_t channel = 0; channel < 2; ++channel) {
        auto scaled = int64_t(value[channel]) * gain_ / 65536;
        sounded_ |= scaled != 0;
        stereo[frame * 2 + channel] += scaled;
      }
      continue;
    }
    for (uint32_t step = 0; step < advance_; ++step)
      push(static_cast<uint32_t>(frame));
    if (empty())
      break;
    auto position = phase_ * phases_;
    auto index = position / outputRate_;
    auto fraction = static_cast<int64_t>(position % outputRate_);
    auto *first = coefficients_.data() + index * taps_;
    auto *second = first + taps_;
    for (uint32_t channel = 0; channel < channels_; ++channel) {
      int64_t a = 0, b = 0;
      for (size_t tap = 0; tap < taps_; ++tap)
        a += int64_t(history_[head_ + tap][channel]) * first[tap];
      if (fraction) {
        for (size_t tap = 0; tap < taps_; ++tap)
          b += int64_t(history_[head_ + tap][channel]) * second[tap];
        a += (b - a) * fraction / outputRate_;
      }
      auto value = (a / kCoefficientScale) * gain_ / 65536;
      sounded_ |= value != 0;
      stereo[frame * 2 + channel] += value;
      if (channels_ == 1)
        stereo[frame * 2 + 1] += value;
    }
    phase_ += rate_;
    advance_ = static_cast<uint32_t>(phase_ / outputRate_);
    phase_ %= outputRate_;
  }
  // Zero padding advances the input clock through underruns while a tail remains. Once all
  // history has expired, a later packet starts from zero history and a fresh rational phase.
  if (empty()) {
    phase_ = 0;
    advance_ = 1;
  }
}
bool render(std::span<Source *> sources, std::span<uint8_t> stereo, uint32_t masterGain) {
  assert(stereo.size() % 4 == 0 && stereo.size() <= 4096);
  std::array<int64_t, 2048> accumulated{};
  auto samples = std::span(accumulated).first(stereo.size() / 2);
  for (auto *source : sources) {
    source->mix(samples);
  }
  auto audible = false;
  for (size_t sample = 0; sample < samples.size(); ++sample) {
    auto value = static_cast<uint16_t>(
        std::clamp<int64_t>((samples[sample] * masterGain) / 65536, -32768, 32767));
    audible |= value != 0;
    stereo[sample * 2] = static_cast<uint8_t>(value);
    stereo[sample * 2 + 1] = static_cast<uint8_t>(uint32_t{value} >> 8u);
  }
  return audible;
}
} // namespace desktop::audio

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Sound for a headset's call
 *   Desktop Drivers
 **********************************************************/
#include "voice.h"
#include "../../services/audio/mixer.h"
#include "libsbc.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <deque>
#include <optional>

namespace desktop::bluetooth {
namespace {
// Samples at one rate made mono ones at another, by the Audio service's resampler.
class Converter {
public:
  Converter(uint32_t from, uint32_t channels, uint32_t to)
      : channels_(channels), source_(from, channels, to) {}

  // Gives the samples `from` makes, to whoever takes them.
  template <typename Take> void add(std::span<const int16_t> samples, Take take) {
    // The filter may hold the last few until the next come, so each run is kept until the one after
    // it has been read.
    auto &held = held_[turn_ ^= 1];
    held.resize(samples.size_bytes());
    std::memcpy(held.data(), samples.data(), held.size());
    source_.enqueue({held.data(), static_cast<uint32_t>(samples.size() / channels_), turn_});
    auto count = source_.available();
    mixed_.assign(size_t{count} * 2, 0);
    source_.mix(mixed_);
    source_.completed.clear();
    for (uint32_t frame = 0; frame < count; ++frame) {
      auto both = mixed_[size_t{frame} * 2] + mixed_[size_t{frame} * 2 + 1];
      take(static_cast<int16_t>(std::clamp<int64_t>(both / 2, -32768, 32767)));
    }
  }

private:
  uint32_t channels_;
  audio::Source source_;
  std::array<std::vector<uint8_t>, 2> held_;
  uint32_t turn_ = 0;
  std::vector<int64_t> mixed_;
};

// The controller has the codec, and is given samples and gives them.
class CvsdVoice : public Voice {
public:
  static constexpr uint32_t kLinkRate = 8000;

  void play(std::span<const int16_t> samples) override {
    down_.add(samples, [this](int16_t sample) { waiting_.push_back(sample); });
  }
  uint32_t queued() const override {
    return static_cast<uint32_t>(waiting_.size()) * (kPlayedRate / kLinkRate);
  }
  void send(std::span<uint8_t> bytes) override {
    for (auto &byte : bytes) {
      // A sample may be split between two of the link's packets.
      if (!half_) {
        auto sample = waiting_.empty() ? int16_t{0} : waiting_.front();
        if (!waiting_.empty()) {
          waiting_.pop_front();
        }
        byte = static_cast<uint8_t>(sample);
        half_ = static_cast<uint8_t>(static_cast<uint16_t>(sample) >> 8);
      } else {
        byte = *half_;
        half_.reset();
      }
    }
  }

  void receive(std::span<const uint8_t> bytes, const Heard &heard) override {
    samples_.clear();
    for (auto byte : bytes) {
      if (low_) {
        samples_.push_back(static_cast<int16_t>(*low_ | (byte << 8)));
        low_.reset();
      } else {
        low_ = byte;
      }
    }
    give(heard);
  }
  void lost(size_t count, const Heard &heard) override {
    // As silence, which keeps the place where each sample starts.
    receive(std::vector<uint8_t>(count), heard);
  }

  uint32_t bytesPerSecond() const override { return kLinkRate * 2; }

private:
  void give(const Heard &heard) {
    heard_.clear();
    up_.add(samples_, [this](int16_t sample) { heard_.push_back(sample); });
    if (!heard_.empty()) {
      heard(heard_);
    }
  }

  Converter down_{kPlayedRate, 2, kLinkRate};
  std::deque<int16_t> waiting_;
  std::optional<uint8_t> half_, low_;
  Converter up_{kLinkRate, 1, kRate};
  std::vector<int16_t> samples_, heard_;
};

// This side has the codec. Each frame of 120 samples takes 60 bytes: a byte that starts it, one
// that numbers it from 0 to 3 with each bit twice, the frame, and one that is not used
// (HFP 1.8, 5.7.2).
class MsbcVoice : public Voice {
public:
  static constexpr size_t kPacket = 60, kHeader = 2, kSamples = SBC_MSBC_SAMPLES;
  static constexpr uint8_t kStart = 0x01, kSync = 0xad;
  static constexpr std::array<uint8_t, 4> kNumbers{0x08, 0x38, 0xc8, 0xf8};

  MsbcVoice() {
    sbc_reset(&encoder_);
    sbc_reset(&decoder_);
    format_.msbc = true;
  }

  void play(std::span<const int16_t> samples) override {
    down_.add(samples, [this](int16_t sample) { waiting_.push_back(sample); });
  }
  uint32_t queued() const override {
    return static_cast<uint32_t>(waiting_.size()) * (kPlayedRate / kRate);
  }
  void send(std::span<uint8_t> bytes) override {
    for (auto &byte : bytes) {
      if (sent_ == kPacket) {
        encode();
        sent_ = 0;
      }
      byte = packet_[sent_++];
    }
  }

  void receive(std::span<const uint8_t> bytes, const Heard &heard) override {
    received_.insert(received_.end(), bytes.begin(), bytes.end());
    size_t at = 0;
    while (received_.size() - at >= kPacket) {
      auto packet = std::span<const uint8_t>(received_).subspan(at, kPacket);
      auto number = std::ranges::find(kNumbers, packet[1]);
      if ((packet[0] != kStart) || (number == kNumbers.end()) || (packet[kHeader] != kSync)) {
        ++at;
        continue;
      }
      auto count = static_cast<unsigned>(number - kNumbers.begin());
      for (; next_ && (*next_ != count); next_ = (*next_ + 1) & 3) {
        decode(nullptr, heard);
      }
      decode(packet.data() + kHeader, heard);
      next_ = (count + 1) & 3;
      at += kPacket;
    }
    received_.erase(received_.begin(), received_.begin() + static_cast<ptrdiff_t>(at));
  }
  // The next frame's number says how many went.
  void lost(size_t, const Heard &) override { received_.clear(); }

  uint32_t bytesPerSecond() const override { return kPacket * kRate / kSamples; }

private:
  void encode() {
    std::array<int16_t, kSamples> samples{};
    auto count = std::min(waiting_.size(), kSamples);
    std::copy_n(waiting_.begin(), count, samples.begin());
    waiting_.erase(waiting_.begin(), waiting_.begin() + static_cast<ptrdiff_t>(count));
    packet_[0] = kStart;
    packet_[1] = kNumbers[number_];
    number_ = (number_ + 1) & 3;
    (void)sbc_encode(&encoder_, samples.data(), 1, nullptr, 0, &format_, packet_.data() + kHeader,
                     SBC_MSBC_SIZE);
    packet_[kPacket - 1] = 0;
  }

  // Without a frame, or with one that is damaged, what came before it dies away.
  void decode(const uint8_t *frame, const Heard &heard) {
    std::array<int16_t, kSamples> samples{};
    sbc_frame format = format_;
    if (!frame || (sbc_decode(&decoder_, frame, SBC_MSBC_SIZE, &format, samples.data(), 1, nullptr,
                              0) != 0)) {
      format = format_;
      (void)sbc_decode(&decoder_, nullptr, 0, &format, samples.data(), 1, nullptr, 0);
    }
    heard(samples);
  }

  sbc_frame format_{};
  Converter down_{kPlayedRate, 2, kRate};
  std::deque<int16_t> waiting_;
  sbc_t encoder_{};
  std::array<uint8_t, kPacket> packet_{};
  size_t sent_ = kPacket;
  unsigned number_ = 0;

  sbc_t decoder_{};
  std::vector<uint8_t> received_;
  std::optional<unsigned> next_;
};
} // namespace

std::unique_ptr<Voice> Voice::create(hfp::Codec codec) {
  if (codec == hfp::Codec::kMsbc) {
    return std::make_unique<MsbcVoice>();
  }
  return std::make_unique<CvsdVoice>();
}
} // namespace desktop::bluetooth

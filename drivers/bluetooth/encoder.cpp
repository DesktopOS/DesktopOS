/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Sound for a Bluetooth audio stream
 *   Desktop Drivers
 **********************************************************/
#include "encoder.h"
#include "libsbc.h"

#include <aacenc_lib.h>
#include <algorithm>
#include <utility>

namespace desktop::bluetooth {
namespace {
using avdtp::Aac;
using avdtp::Bytes;
using avdtp::Rtp;
using avdtp::Sbc;

// As many whole frames as fit in each packet, after a byte that counts them in four bits.
class SbcEncoder : public Encoder {
public:
  static constexpr size_t kMostFrames = 15, kHeader = Rtp::kHeader + 1;

  static size_t framesPerPacket(const Sbc &codec, size_t most) {
    return most < kHeader ? 0 : std::min(kMostFrames, (most - kHeader) / codec.frameSize());
  }

  SbcEncoder(const Sbc &codec, size_t most)
      : Encoder(Sbc::kFrameSamples), codec_(codec), frames_(framesPerPacket(codec, most)) {
    frame_.freq = SBC_FREQ_48K;
    frame_.mode = SBC_MODE_JOINT_STEREO;
    frame_.bam = SBC_BAM_LOUDNESS;
    frame_.nblocks = 16;
    frame_.nsubbands = 8;
    frame_.bitpool = codec.bitpool;
    sbc_reset(&encoder_);
  }

  unsigned packetFrames() const override {
    return static_cast<unsigned>(frames_ * Sbc::kFrameSamples);
  }
  // Its eight subbands' filters, of 80 taps on each side.
  unsigned delay() const override { return 73; }
  std::string describe() const override {
    return "SBC with a bitpool of " + std::to_string(codec_.bitpool) + ", " +
           std::to_string(frames_) + " frames to a packet";
  }

private:
  void add(std::span<const int16_t> block, const Send &send) override {
    if (packet_.empty()) {
      packet_.resize(kHeader);
    }
    auto at = packet_.size(), size = codec_.frameSize();
    packet_.resize(at + size);
    (void)sbc_encode(&encoder_, block.data(), 2, block.data() + 1, 2, &frame_, packet_.data() + at,
                     static_cast<unsigned>(size));
    if (++held_ == frames_) {
      flush(send);
    }
  }
  void flush(const Send &send) override {
    if (held_) {
      packet_[Rtp::kHeader] = static_cast<uint8_t>(held_);
      rtp_.stamp(packet_, static_cast<unsigned>(held_ * Sbc::kFrameSamples), false);
      send(std::exchange(packet_, {}));
      held_ = 0;
    }
  }
  void clear() override {
    sbc_reset(&encoder_);
    packet_.clear();
    held_ = 0;
  }

  Sbc codec_;
  size_t frames_;
  sbc_t encoder_{};
  sbc_frame frame_{};
  Bytes packet_;
  size_t held_ = 0;
};

// One frame in each packet, as an MPEG-4 audio multiplex element (LATM) that carries its own
// configuration, so a sink can start at any.
class AacEncoder : public Encoder {
public:
  // What a packet carries beside the frame: the RTP header, and the element's configuration and
  // length, which take 11 bytes for a frame that fills the longest packet.
  static constexpr size_t kOverhead = Rtp::kHeader + 12;

  static std::unique_ptr<AacEncoder> create(const Aac &codec, size_t most) {
    if (most <= kOverhead) {
      return nullptr;
    }
    // Every frame fits its packet, and the average is far enough below that for a hard one to
    // take what easy ones left.
    auto peak = static_cast<uint32_t>((most - kOverhead) * 8 * avdtp::kRate / Aac::kFrameSamples);
    auto rate = std::min(codec.rate(), peak / 4 * 3);
    std::unique_ptr<AacEncoder> encoder(new AacEncoder(rate, most));
    auto &handle = encoder->encoder_;
    if (aacEncOpen(&handle, 0x01, 2) != AACENC_OK) {
      return nullptr;
    }
    const std::pair<AACENC_PARAM, UINT> parameters[] = {
        {AACENC_AOT, AOT_MP2_AAC_LC}, {AACENC_SAMPLERATE, avdtp::kRate},
        {AACENC_CHANNELMODE, MODE_2}, {AACENC_BITRATE, rate},
        {AACENC_PEAK_BITRATE, peak},  {AACENC_TRANSMUX, TT_MP4_LATM_MCP1},
        {AACENC_HEADER_PERIOD, 1},    {AACENC_AFTERBURNER, 1},
    };
    for (auto [parameter, value] : parameters) {
      if (aacEncoder_SetParam(handle, parameter, value) != AACENC_OK) {
        return nullptr;
      }
    }
    AACENC_InfoStruct information{};
    if ((aacEncEncode(handle, nullptr, nullptr, nullptr, nullptr) != AACENC_OK) ||
        (aacEncInfo(handle, &information) != AACENC_OK) ||
        (information.frameLength != Aac::kFrameSamples)) {
      return nullptr;
    }
    encoder->delay_ = information.nDelay;
    return encoder;
  }
  ~AacEncoder() override {
    if (encoder_) {
      (void)aacEncClose(&encoder_);
    }
  }

  unsigned packetFrames() const override { return Aac::kFrameSamples; }
  unsigned delay() const override { return delay_; }
  std::string describe() const override {
    return "AAC at " + std::to_string(rate_ / 1000) + " kbit/s";
  }

private:
  AacEncoder(uint32_t rate, size_t most) : Encoder(Aac::kFrameSamples), rate_(rate), most_(most) {}

  void add(std::span<const int16_t> block, const Send &send) override {
    Bytes packet(most_);
    // The library reads its input through a pointer that could write it.
    void *in = const_cast<int16_t *>(block.data()), *out = packet.data() + Rtp::kHeader;
    INT inKind = IN_AUDIO_DATA, inSize = static_cast<INT>(block.size_bytes()),
        inElement = sizeof(int16_t);
    INT outKind = OUT_BITSTREAM_DATA, outSize = static_cast<INT>(most_ - Rtp::kHeader),
        outElement = 1;
    AACENC_BufDesc from{1, &in, &inKind, &inSize, &inElement};
    AACENC_BufDesc to{1, &out, &outKind, &outSize, &outElement};
    AACENC_InArgs give{static_cast<INT>(block.size()), 0};
    AACENC_OutArgs made{};
    if ((aacEncEncode(encoder_, &from, &to, &give, &made) != AACENC_OK) ||
        (made.numOutBytes <= 0)) {
      return;
    }
    packet.resize(Rtp::kHeader + static_cast<size_t>(made.numOutBytes));
    rtp_.stamp(packet, Aac::kFrameSamples, true);
    send(std::move(packet));
  }
  void flush(const Send &) override {}
  void clear() override {
    (void)aacEncoder_SetParam(encoder_, AACENC_CONTROL_STATE, AACENC_INIT_ALL);
    (void)aacEncEncode(encoder_, nullptr, nullptr, nullptr, nullptr);
  }

  uint32_t rate_;
  size_t most_;
  HANDLE_AACENCODER encoder_ = nullptr;
  unsigned delay_ = 0;
};
} // namespace

std::unique_ptr<Encoder> Encoder::create(const avdtp::Format &format, size_t most) {
  if (const auto *aac = std::get_if<Aac>(&format)) {
    return AacEncoder::create(*aac, most);
  }
  const auto &sbc = std::get<Sbc>(format);
  return SbcEncoder::framesPerPacket(sbc, most) ? std::make_unique<SbcEncoder>(sbc, most) : nullptr;
}

void Encoder::encode(std::span<const int16_t> samples, const Send &send) {
  while (!samples.empty()) {
    fresh_ = false;
    auto count = std::min(block_.size() - filled_, samples.size());
    std::ranges::copy(samples.first(count), block_.begin() + static_cast<ptrdiff_t>(filled_));
    samples = samples.subspan(count);
    filled_ += count;
    if (filled_ == block_.size()) {
      filled_ = 0;
      add(block_, send);
    }
  }
}

void Encoder::finish(const Send &send) {
  if (fresh_) {
    return;
  }
  // The decoder gives the last sample back once it has `delay` more, in whole frames.
  auto held = filled_ + size_t{2} * delay();
  auto rounded = (held + block_.size() - 1) / block_.size() * block_.size();
  encode(std::vector<int16_t>(rounded - filled_), send);
  flush(send);
  reset();
}

void Encoder::reset() {
  if (!std::exchange(fresh_, true)) {
    filled_ = 0;
    clear();
  }
}
} // namespace desktop::bluetooth

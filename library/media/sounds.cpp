/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Sound in containers that small decoders decode
 *   Desktop Libraries
 **********************************************************/
#include "bytes.h"
#include "decoders.h"
#include <ALACBitUtilities.h>
#include <ALACDecoder.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <dr_flac.h>
#include <dr_mp3.h>
#include <limits>

// PCM, MPEG audio through dr_mp3, FLAC through dr_flac and Apple Lossless through Apple's decoder,
// as MP4, QuickTime and Matroska carry them, configured as <media/streams.h> says. Each gives one
// or two channels, the front left and right of a stream with more. See README.md#decoders.
namespace desktop::media {
namespace {

int16_t clamped(double sample) {
  return static_cast<int16_t>(std::clamp(std::lround(sample * 32767.0), -32768L, 32767L));
}

// Which of a stream's `count` channels are its front left and right, in an order where they are
// the first two, as WAVE's, QuickTime's, Matroska's and FLAC's are.
std::array<uint32_t, 2> frontOf(uint32_t count) { return {0, count > 1 ? 1u : 0u}; }

// Appends a frame of `count` channels, each read by `sample`, as one or two.
template <typename Sample>
void appendFrame(std::vector<int16_t> &into, uint32_t channels, std::array<uint32_t, 2> front,
                 Sample sample) {
  into.push_back(sample(front[0]));
  if (channels == 2) {
    into.push_back(sample(front[1]));
  }
}

// Linear PCM of 8, 16, 24 or 32-bit integers or 32 or 64-bit floating point, either endianness.
// 8-bit samples are unsigned, as WAVE's are, but where QuickTime's 'twos' entry says signed.
class Pcm : public AudioDecoder {
public:
  bool open(const Track &track) {
    bits_ = track.bits;
    floating_ = track.floating;
    bigEndian_ = track.bigEndian;
    signed8_ = track.tag == fourcc("twos");
    channelsIn_ = track.channels;
    auto valid = floating_ ? (bits_ == 32 || bits_ == 64)
                           : (bits_ == 8 || bits_ == 16 || bits_ == 24 || bits_ == 32);
    if (!valid || channelsIn_ == 0 || channelsIn_ > 64 || track.rate == 0) {
      return false;
    }
    rate = track.rate;
    channels = std::min(channelsIn_, 2u);
    return true;
  }

  bool decode(const Packet &packet, std::vector<int16_t> &into) override {
    auto bytes = static_cast<size_t>(bits_ / 8);
    auto frame = bytes * channelsIn_;
    const auto *data = packet.data.data();
    auto front = frontOf(channelsIn_);
    for (size_t at = 0; at + frame <= packet.data.size(); at += frame) {
      appendFrame(into, channels, front,
                  [&](uint32_t channel) { return sampleAt(data + at + channel * bytes); });
    }
    return true;
  }

  void reset() override {}

private:
  // The sample's bytes from the most significant, as a number of `bits_` bits.
  uint64_t raw(const uint8_t *at) const {
    uint64_t value = 0;
    auto bytes = bits_ / 8;
    for (int index = 0; index < bytes; ++index) {
      auto byte = bigEndian_ ? at[index] : at[bytes - 1 - index];
      value = value << 8 | byte;
    }
    return value;
  }

  int16_t sampleAt(const uint8_t *at) const {
    auto value = raw(at);
    if (floating_) {
      if (bits_ == 32) {
        auto narrow = static_cast<uint32_t>(value);
        float sample = 0;
        std::memcpy(&sample, &narrow, sizeof(sample));
        return clamped(sample);
      }
      double sample = 0;
      std::memcpy(&sample, &value, sizeof(sample));
      return clamped(sample);
    }
    if (bits_ == 8) {
      return static_cast<int16_t>(signed8_ ? static_cast<int8_t>(value) * 256
                                           : (static_cast<int>(value) - 128) * 256);
    }
    // The top 16 bits of a signed number of `bits_` bits.
    return static_cast<int16_t>(static_cast<uint16_t>(value >> (bits_ - 16)));
  }

  int bits_ = 0;
  bool floating_ = false, bigEndian_ = false, signed8_ = false;
  uint32_t channelsIn_ = 0;
};

// MPEG-1 and MPEG-2 audio, layers I to III, a packet holding one frame or more, through dr_mp3's
// frame decoder, which says each frame's rate and channels.
class MpegAudio : public AudioDecoder {
public:
  bool open(const Track &track) {
    drmp3dec_init(&decoder_);
    rate = track.rate;
    channels = std::clamp(track.channels, 1u, 2u);
    return true;
  }

  bool decode(const Packet &packet, std::vector<int16_t> &into) override {
    const auto *data = packet.data.data();
    auto left = static_cast<int>(
        std::min<size_t>(packet.data.size(), static_cast<size_t>(std::numeric_limits<int>::max())));
    while (left > 0) {
      drmp3dec_frame_info information{};
      auto samples = drmp3dec_decode_frame(&decoder_, data, left, frame_.data(), &information);
      if (information.frame_bytes <= 0) {
        break;
      }
      data += information.frame_bytes;
      left -= information.frame_bytes;
      if (samples <= 0 || information.channels <= 0) {
        continue;
      }
      rate = static_cast<uint32_t>(information.sample_rate);
      channels = static_cast<uint32_t>(std::min(information.channels, 2));
      into.insert(into.end(), frame_.begin(),
                  frame_.begin() + static_cast<ptrdiff_t>(samples) * information.channels);
    }
    return true;
  }

  void reset() override { drmp3dec_init(&decoder_); }

private:
  drmp3dec decoder_{};
  // Samples are 16-bit, since dr_libs.cpp does not ask dr_mp3 for floating point.
  std::array<drmp3_int16, DRMP3_MAX_SAMPLES_PER_FRAME> frame_{};
};

// FLAC, configured by "fLaC" and its metadata blocks, each packet a frame. dr_flac reads streams
// rather than frames, so each frame is decoded as a stream of its own: the configuration's stream
// information, saying the stream's length unknown, then the frame.
class Flac : public AudioDecoder {
public:
  bool open(const Track &track) {
    const auto &config = track.config;
    constexpr size_t kInformation = 34;
    // The first block after the marker, which must be the stream information.
    if (config.size() < 8 + kInformation || std::memcmp(config.data(), "fLaC", 4) != 0 ||
        (config[4] & 0x7f) != 0) {
      return false;
    }
    stream_.assign(config.begin(), config.begin() + 8 + kInformation);
    // The last block, and of a stream whose length is not known.
    stream_[4] = 0x80;
    stream_[8 + 13] &= 0xf0;
    std::fill(stream_.begin() + 8 + 14, stream_.begin() + 8 + 18, 0);
    const auto *information = stream_.data() + 8;
    rate = static_cast<uint32_t>(information[10]) << 12 |
           static_cast<uint32_t>(information[11]) << 4 | information[12] >> 4;
    channelsIn_ = ((information[12] >> 1) & 0x7) + 1u;
    channels = std::min(channelsIn_, 2u);
    header_ = stream_.size();
    return rate != 0;
  }

  bool decode(const Packet &packet, std::vector<int16_t> &into) override {
    stream_.resize(header_);
    stream_.insert(stream_.end(), packet.data.begin(), packet.data.end());
    auto *flac = drflac_open_memory(stream_.data(), stream_.size(), nullptr);
    if (!flac) {
      return false;
    }
    std::vector<int16_t> frames(4096 * static_cast<size_t>(channelsIn_));
    auto front = frontOf(channelsIn_);
    for (;;) {
      auto read = drflac_read_pcm_frames_s16(flac, 4096, frames.data());
      if (read == 0) {
        break;
      }
      for (drflac_uint64 frame = 0; frame < read; ++frame) {
        const auto *samples = frames.data() + frame * channelsIn_;
        appendFrame(into, channels, front, [&](uint32_t channel) { return samples[channel]; });
      }
    }
    drflac_close(flac);
    return true;
  }

  void reset() override {}

private:
  std::vector<uint8_t> stream_;
  size_t header_ = 0;
  uint32_t channelsIn_ = 0;
};

// Apple Lossless, configured by its ALACSpecificConfig, through Apple's decoder, which gives 16-bit
// samples, 20 and 24-bit ones in three bytes, and 32-bit ones in four, little-endian. Its channels
// are in its own order: the center first for three or more, then the front left and right.
class Alac : public AudioDecoder {
public:
  bool open(const Track &track) {
    if (track.config.size() < sizeof(ALACSpecificConfig)) {
      return false;
    }
    std::vector<uint8_t> cookie = track.config;
    if (decoder_.Init(cookie.data(), static_cast<uint32_t>(cookie.size())) != 0) {
      return false;
    }
    const auto &config = decoder_.mConfig;
    channelsIn_ = config.numChannels;
    bits_ = config.bitDepth;
    if (channelsIn_ == 0 || channelsIn_ > 8 || config.frameLength == 0 ||
        config.frameLength > 65536 || config.sampleRate == 0 ||
        (bits_ != 16 && bits_ != 20 && bits_ != 24 && bits_ != 32)) {
      return false;
    }
    rate = config.sampleRate;
    channels = std::min(channelsIn_, 2u);
    bytes_ = bits_ == 16 ? 2 : bits_ == 32 ? 4 : 3;
    buffer_.resize(static_cast<size_t>(config.frameLength) * channelsIn_ * bytes_);
    // The center comes first in each layout of three or more channels, and two more fronts before
    // the left and right in that of eight.
    front_ = channelsIn_ == 8   ? std::array<uint32_t, 2>{3, 4}
             : channelsIn_ >= 3 ? std::array<uint32_t, 2>{1, 2}
                                : frontOf(channelsIn_);
    return true;
  }

  bool decode(const Packet &packet, std::vector<int16_t> &into) override {
    // The bit reader takes the bytes as its own, though it only reads them.
    packet_.assign(packet.data.begin(), packet.data.end());
    BitBuffer bits;
    BitBufferInit(&bits, packet_.data(), static_cast<uint32_t>(packet_.size()));
    uint32_t decoded = 0;
    if (decoder_.Decode(&bits, buffer_.data(), decoder_.mConfig.frameLength, channelsIn_,
                        &decoded) != 0) {
      return false;
    }
    decoded = std::min(decoded, decoder_.mConfig.frameLength);
    for (uint32_t frame = 0; frame < decoded; ++frame) {
      const auto *samples = buffer_.data() + static_cast<size_t>(frame) * channelsIn_ * bytes_;
      appendFrame(into, channels, front_, [&](uint32_t channel) {
        // The top two bytes of the little-endian sample.
        const auto *sample = samples + channel * bytes_;
        return static_cast<int16_t>(sample[bytes_ - 1] << 8 | sample[bytes_ - 2]);
      });
    }
    return true;
  }

  void reset() override {}

private:
  ALACDecoder decoder_;
  std::vector<uint8_t> buffer_, packet_;
  uint32_t channelsIn_ = 0, bits_ = 0, bytes_ = 2;
  std::array<uint32_t, 2> front_{0, 1};
};
} // namespace

std::unique_ptr<AudioDecoder> openSmallAudio(const Track &track) {
  switch (track.codec) {
  case Codec::kPcm: {
    auto decoder = std::make_unique<Pcm>();
    return decoder->open(track) ? std::move(decoder) : nullptr;
  }
  case Codec::kMp3:
  case Codec::kMp2: {
    auto decoder = std::make_unique<MpegAudio>();
    return decoder->open(track) ? std::move(decoder) : nullptr;
  }
  case Codec::kFlac: {
    auto decoder = std::make_unique<Flac>();
    return decoder->open(track) ? std::move(decoder) : nullptr;
  }
  case Codec::kAlac: {
    auto decoder = std::make_unique<Alac>();
    return decoder->open(track) ? std::move(decoder) : nullptr;
  }
  default:
    return nullptr;
  }
}
} // namespace desktop::media

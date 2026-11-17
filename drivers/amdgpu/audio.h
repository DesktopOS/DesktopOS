/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU HDMI audio arithmetic
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <display/edid.h>
#include <optional>
#include <string>
#include <vector>

// What amdgpu's display core writes for a lit HDMI display's sound, worked out from its EDID and
// timing: the audio endpoint the GPU's HDA codec reads the display's description from
// (dce_aud_az_configure), the stream encoder's audio clock regeneration and channel status
// (enc1_se_setup_hdmi_audio and enc1_se_audio_setup), and the audio DTO
// (dce_aud_wall_dto_setup). Arithmetic only, so it is tested on the build machine against what
// amdgpu wrote for the laptop's HDMI monitor (audio_test.cpp). See HDMI audio in the README.
namespace desktop::amdgpu {

// An audio endpoint's registers, reached through the endpoint's index and data pair.
namespace endpoint {
inline constexpr uint8_t kChannelSpeaker = 0x25;
inline constexpr uint8_t kAcpData = 0x27;
inline constexpr uint8_t kAudioDescriptor0 = 0x28;
inline constexpr uint8_t kLipsync = 0x37;
inline constexpr uint8_t kHbr = 0x38;
inline constexpr uint8_t kSinkInfo0 = 0x3a;
inline constexpr uint8_t kHotPlugControl = 0x54;
inline constexpr unsigned kAudioDescriptors = 14;
inline constexpr unsigned kSinkInfos = 9;

// CHANNEL_SPEAKER's fields amdgpu sets: the speaker allocation, which connection carries the
// sound, and the low bit of its extra connection information and the LFE playback level, cleared.
inline constexpr uint32_t kSpeakerAllocation = 0x0000007f;
inline constexpr uint32_t kHdmiConnection = 0x00010000;
inline constexpr uint32_t kDpConnection = 0x00020000;
inline constexpr uint32_t kExtraConnectionFirst = 0x00040000;
inline constexpr uint32_t kLfePlaybackLevel = 0x03000000;
inline constexpr uint32_t kSupportsAi = 0x00000040;
inline constexpr uint32_t kVideoLipsync = 0x000000ff;
inline constexpr uint32_t kAudioLipsync = 0x0000ff00;
inline constexpr uint32_t kHbrCapable = 0x00000001;
inline constexpr uint32_t kClockGatingDisable = 0x00000001;
inline constexpr uint32_t kAudioEnabled = 0x80000000;
} // namespace endpoint

// A short audio descriptor's coding types amdgpu's endpoint has no descriptor for: One Bit Audio
// and DST.
inline constexpr uint8_t kFormatLpcm = 1;
inline constexpr uint8_t kFormatOneBit = 9;
inline constexpr uint8_t kFormatDst = 13;

// The port identifiers amdgpu writes for every display, having no container identifier for one.
inline constexpr uint32_t kPortIdentifier[] = {0x5558859e, 0x0d989449};
// SINK_INFO's description holds this many characters, its terminator counted in its length.
inline constexpr size_t kSinkDescription = 18;

// What a display says of its sound, as amdgpu's fill_audio_info passes it to the display core:
// its short audio descriptors where its CTA-861 extension is revision 3 or later, and its speaker
// allocation, or front left, right and center where it gives none. A display whose extension says
// it takes basic audio without listing LPCM is given basic audio's descriptor, two channels at 32,
// 44.1 and 48 kHz in 16 bits, which amdgpu would leave silent.
struct SinkAudio {
  std::vector<display::AudioDescriptor> descriptors;
  uint8_t speakers = 0;
  // EDID's manufacturer code and product, as two bytes each in its order, and its name.
  uint16_t manufacturer = 0;
  uint16_t product = 0;
  std::string name;
  // Its HDMI vendor block's progressive video and audio latencies, zero where it gives none.
  uint8_t videoLatency = 0;
  uint8_t audioLatency = 0;
};

inline std::optional<SinkAudio> sinkAudio(const display::Edid &edid) {
  constexpr uint8_t kDefaultSpeakers = 5;
  const auto &audio = edid.audio;
  SinkAudio sink;
  if (audio.ctaRevision >= 3) {
    sink.descriptors = audio.descriptors;
  }
  auto lpcm = [](const display::AudioDescriptor &each) { return each.format() == kFormatLpcm; };
  if (audio.basic && std::none_of(sink.descriptors.begin(), sink.descriptors.end(), lpcm)) {
    sink.descriptors.push_back({{(kFormatLpcm << 3) | 1, 0x07, 0x01}});
  }
  if (sink.descriptors.empty()) {
    return std::nullopt;
  }
  sink.speakers = audio.speakersGiven ? audio.speakers : kDefaultSpeakers;
  // The PNP code's three letters in five bits each, as EDID's bytes 8 and 9 hold them, read as
  // amdgpu reads them, the first byte low.
  uint16_t code = 0;
  for (auto letter : edid.manufacturer) {
    code = static_cast<uint16_t>((code << 5) | ((letter - '@') & 0x1f));
  }
  sink.manufacturer = static_cast<uint16_t>((code >> 8) | (code << 8));
  sink.product = edid.product;
  sink.name = edid.name;
  sink.videoLatency = audio.videoLatency;
  sink.audioLatency = audio.audioLatency;
  return sink;
}

// HDMI's audio clock regeneration for one sample rate: N, and the CTS amdgpu writes for it.
struct Regeneration {
  uint32_t n = 0;
  uint32_t cts = 0;
};

struct AudioPlan {
  // The endpoint's CHANNEL_SPEAKER speaker allocation, ACP_DATA's SUPPORTS_AI, and its
  // descriptors by coding type from LPCM, empty for those not written, One Bit Audio's and DST's.
  uint32_t speakerAllocation = 0;
  bool supportsAi = false;
  std::array<std::optional<uint32_t>, endpoint::kAudioDescriptors> descriptors{};
  // Whether eight channels at 192 kHz fit the timing's blanking, which high bit rate audio needs.
  bool hbrCapable = false;
  uint8_t videoLatency = 0;
  uint8_t audioLatency = 0;
  std::array<uint32_t, endpoint::kSinkInfos> sinkInfo{};
  // The stream encoder's channels, AFMT_AUDIO_CHANNEL_ENABLE, and its clock regeneration at 32,
  // 44.1 and 48 kHz.
  uint32_t channels = 0;
  Regeneration at32{}, at44{}, at48{};
  // The audio DTO, generating 24 MHz in 100 Hz units against the pixel clock.
  uint32_t dtoPhase = 0;
  uint32_t dtoModule = 0;
};

namespace audio {
// union audio_sample_rates' bits, as a short audio descriptor's second byte holds them.
inline constexpr uint8_t kRate88 = 0x08, kRate96 = 0x10, kRate176 = 0x20, kRate192 = 0x40;

// check_audio_bandwidth_hdmi: the rates a timing's blanking carries for `channels` channels in
// eight-bit color, from `rates`. Its arithmetic is amdgpu's, unsigned overflow and all.
inline uint8_t carriedRates(const display::Timing &timing, uint32_t channels, uint8_t rates) {
  auto clock100Hz = timing.pixelClockKhz * 10;
  bool limit48 = false, limit88 = false, limit96 = false, limit176 = false;
  if (channels > 2) {
    if ((clock100Hz <= 270000) && (timing.height <= 576) && !timing.interlaced) {
      limit48 = true;
    } else if ((clock100Hz <= 540000) && (timing.height <= 576) && !timing.interlaced) {
      limit176 = true;
    }
  }
  uint32_t blank = timing.horizontalTotal - timing.width;
  blank -= 58;
  blank -= 16;
  uint32_t samples = blank * 10;
  samples /= 32;
  samples *= timing.height;
  samples *= static_cast<uint32_t>(uint64_t{timing.pixelClockKhz} * 1000 /
                                   (uint64_t{timing.horizontalTotal} * timing.verticalTotal));
  samples /= 10;
  if (samples < 88200) {
    limit48 = true;
  } else if (samples < 96000) {
    limit88 = true;
  } else if (samples < 176400) {
    limit96 = true;
  } else if (samples < 192000) {
    limit176 = true;
  }
  if (limit176) {
    rates &= ~kRate192;
  }
  if (limit96) {
    rates &= ~(kRate192 | kRate176);
  }
  if (limit88) {
    rates &= ~(kRate192 | kRate176 | kRate96);
  }
  if (limit48) {
    rates &= ~(kRate192 | kRate176 | kRate96 | kRate88);
  }
  return rates;
}

// speakers_to_channels: the channels a speaker allocation's speakers take.
inline uint32_t channelsFor(uint8_t speakers) {
  auto has = [&](unsigned bit) { return (speakers >> bit) & 1u; };
  auto frontPair = has(0), frontCenter = has(2), rearPair = has(3), rearCenter = has(4);
  auto frontCenters = has(5), rearCenters = has(6);
  uint32_t fl = frontPair, fr = frontPair, fc = frontCenter, rl = 0, rr = 0, rc = 0, rrc = 0;
  if (rearPair) {
    rl = rearPair;
    rr = rearPair;
    rc = rearCenter;
  } else {
    rl = rearCenter;
  }
  if (frontCenters) {
    rc = frontCenters;
    rrc = frontCenters;
  } else {
    rc = rearCenters;
    rrc = rearCenters;
  }
  // FL, FR, LFE (which amdgpu leaves out), FC, RL or RC, RR, RC or RLC or FLC, RRC or FRC.
  return fl | (fr << 1) | (fc << 3) | (rl << 4) | (rr << 5) | (rc << 6) | (rrc << 7);
}

// get_audio_clock_info's table for eight-bit color, by pixel clock in 10 kHz: N and CTS at 32,
// 44.1 and 48 kHz.
struct ClockInfo {
  uint32_t pixelClock10Khz;
  Regeneration at32, at44, at48;
};
inline constexpr ClockInfo kClockInfo[] = {
    {2517, {4576, 28125}, {7007, 31250}, {6864, 28125}},
    {2518, {4576, 28125}, {7007, 31250}, {6864, 28125}},
    {2520, {4096, 25200}, {6272, 28000}, {6144, 25200}},
    {2700, {4096, 27000}, {6272, 30000}, {6144, 27000}},
    {2702, {4096, 27027}, {6272, 30030}, {6144, 27027}},
    {2703, {4096, 27027}, {6272, 30030}, {6144, 27027}},
    {5400, {4096, 54000}, {6272, 60000}, {6144, 54000}},
    {5405, {4096, 54054}, {6272, 60060}, {6144, 54054}},
    {7417, {11648, 210937}, {17836, 234375}, {11648, 140625}},
    {7425, {4096, 74250}, {6272, 82500}, {6144, 74250}},
    {14835, {11648, 421875}, {8918, 234375}, {5824, 140625}},
    {14850, {4096, 148500}, {6272, 165000}, {6144, 148500}},
    {29670, {5824, 421875}, {4459, 234375}, {5824, 281250}},
    {29700, {3072, 222750}, {4704, 247500}, {5120, 247500}},
    {59340, {5824, 843750}, {8918, 937500}, {5824, 562500}},
    {59400, {3072, 445500}, {9408, 990000}, {6144, 594000}},
};
} // namespace audio

inline AudioPlan planAudio(const SinkAudio &sink, const display::Timing &timing) {
  AudioPlan plan;
  plan.speakerAllocation = sink.speakers & endpoint::kSpeakerAllocation;
  plan.supportsAi = sink.speakers & 0x80;

  // is_audio_format_supported: of several descriptors of one coding type, the one with the most
  // channels.
  for (uint8_t format = kFormatLpcm; format < kFormatLpcm + endpoint::kAudioDescriptors; ++format) {
    if ((format == kFormatOneBit) || (format == kFormatDst)) {
      continue;
    }
    const display::AudioDescriptor *chosen = nullptr;
    for (const auto &each : sink.descriptors) {
      if ((each.format() == format) && (!chosen || (each.channels() > chosen->channels()))) {
        chosen = &each;
      }
    }
    uint32_t value = 0;
    if (chosen) {
      uint8_t rates = chosen->rates();
      if (format == kFormatLpcm) {
        rates = audio::carriedRates(timing, chosen->channels(), rates);
        value |= uint32_t{rates} << 24;
      }
      value |=
          (chosen->channels() - 1) | (uint32_t{rates} << 8) | (uint32_t{chosen->bytes[2]} << 16);
    }
    plan.descriptors[format - kFormatLpcm] = value;
  }
  plan.hbrCapable = audio::carriedRates(timing, 8, audio::kRate192) & audio::kRate192;
  plan.videoLatency = sink.videoLatency;
  plan.audioLatency = sink.audioLatency;

  plan.sinkInfo[0] = sink.manufacturer | (uint32_t{sink.product} << 16);
  plan.sinkInfo[1] = static_cast<uint32_t>(std::min(sink.name.size() + 1, kSinkDescription));
  plan.sinkInfo[2] = kPortIdentifier[0];
  plan.sinkInfo[3] = kPortIdentifier[1];
  for (size_t index = 0; index < std::min(sink.name.size(), kSinkDescription); ++index) {
    plan.sinkInfo[4 + index / 4] |= uint32_t{static_cast<uint8_t>(sink.name[index])}
                                    << (8 * (index % 4));
  }

  plan.channels = audio::channelsFor(sink.speakers);
  // A pixel clock the table has its own values for, and otherwise HDMI's for other clocks, with
  // the CTS the clock in kHz, which the hardware's measured CTS replaces.
  plan.at32 = {4096, timing.pixelClockKhz};
  plan.at44 = {6272, timing.pixelClockKhz};
  plan.at48 = {6144, timing.pixelClockKhz};
  for (const auto &info : audio::kClockInfo) {
    if (info.pixelClock10Khz == timing.pixelClockKhz / 10) {
      plan.at32 = info.at32;
      plan.at44 = info.at44;
      plan.at48 = info.at48;
    }
  }
  plan.dtoPhase = 24 * 10000;
  plan.dtoModule = timing.pixelClockKhz * 10;
  return plan;
}

} // namespace desktop::amdgpu

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What a display says of itself
 *   Desktop Display Drivers
 **********************************************************/
#pragma once
#include <array>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace desktop::display {

// A detailed timing descriptor: a mode and the blanking around it, in pixels and lines.
struct Timing {
  uint32_t pixelClockKhz = 0;
  uint32_t width = 0;
  uint32_t height = 0;
  // Active plus blanking.
  uint32_t horizontalTotal = 0;
  uint32_t verticalTotal = 0;
  // Where sync starts, counted from the end of the active pixels or lines, and how long it lasts.
  uint32_t horizontalSyncOffset = 0;
  uint32_t horizontalSyncWidth = 0;
  uint32_t verticalSyncOffset = 0;
  uint32_t verticalSyncWidth = 0;
  // Digital separate sync's polarities. Other sync types say nothing of these and read as negative.
  bool horizontalSyncPositive = false;
  bool verticalSyncPositive = false;
  bool interlaced = false;
  // The picture's size as the descriptor gives it, zero where it gives none.
  uint32_t widthMillimeters = 0;
  uint32_t heightMillimeters = 0;

  // Frames a second, in thousandths, rounded down.
  uint32_t refreshMillihertz() const {
    auto pixels = uint64_t{horizontalTotal} * verticalTotal;
    return pixels ? static_cast<uint32_t>(uint64_t{pixelClockKhz} * 1'000'000 / pixels) : 0;
  }

  bool operator==(const Timing &) const = default;
};

// A CTA-861 short audio descriptor: a coding type and channel count, the sample rates it takes,
// and for LPCM its sample sizes, for other types what the type gives there.
struct AudioDescriptor {
  std::array<uint8_t, 3> bytes{};

  uint8_t format() const { return (bytes[0] >> 3) & 0x0f; }
  uint32_t channels() const { return (bytes[0] & 0x07) + 1u; }
  // 32, 44.1, 48, 88.2, 96, 176.4 and 192 kHz from the lowest bit.
  uint8_t rates() const { return bytes[1]; }

  bool operator==(const AudioDescriptor &) const = default;
};

// What a display's CTA-861 extensions say of the sound it takes, all empty for a display that says
// nothing of it, as a DVI display does: the extension's revision, whether it takes basic audio
// (two-channel LPCM at 32, 44.1 and 48 kHz), its short audio descriptors, the first byte of its
// speaker allocation where it gives one, and its HDMI vendor block's progressive video and audio
// latencies, as that block encodes them, where it gives them.
struct EdidAudio {
  uint8_t ctaRevision = 0;
  bool basic = false;
  std::vector<AudioDescriptor> descriptors;
  bool speakersGiven = false;
  uint8_t speakers = 0;
  uint8_t videoLatency = 0;
  uint8_t audioLatency = 0;

  bool operator==(const EdidAudio &) const = default;
};

// The parts of an EDID that the system uses: who made the display, which one it is, how large its
// picture is, the timings it describes in full, and the sound it takes. See parseEdid.
struct Edid {
  // The three-letter PNP manufacturer code, such as "DEL".
  std::string manufacturer;
  uint16_t product = 0;
  // The base block's serial number, zero where it gives none, and the serial number descriptor's
  // text, empty where it has none.
  uint32_t serialNumber = 0;
  std::string serialText;
  // The display name descriptor's text, such as "DELL U2515H", empty where it has none.
  std::string name;
  // The picture's size, zero where it is unknown, as for a projector.
  uint32_t widthMillimeters = 0;
  uint32_t heightMillimeters = 0;
  // Every detailed timing, the base block's first, then each CTA-861 extension's in order. The
  // first is the display's preferred mode, which EDID 1.4 requires and earlier versions flag.
  std::vector<Timing> timings;
  // What its HDMI vendor data blocks say: the fastest TMDS clock it takes, in kHz, from the HDMI
  // Forum's block where it gives one and else from HDMI 1.4's, zero where neither does; and
  // whether it has the SCDC registers HDMI 2.0's scrambling is set up through, which a TMDS clock
  // past 340 MHz needs.
  uint32_t maxTmdsKhz = 0;
  bool scdc = false;
  // Whether a digital display takes YCbCr 4:2:2 besides RGB, as Linux's drm_add_display_info reads
  // it from EDID 1.3 on: a CTA-861 extension of revision 2 or later says so in its fourth byte, or
  // from EDID 1.4 the base block's feature support byte does.
  bool ycbcr422 = false;
  EdidAudio audio;

  bool hasSerial() const { return serialNumber || !serialText.empty(); }

  // Names the display: the manufacturer and product, then the serial number where there is one,
  // as "DEL-D070-TESTSERIAL01". Two displays of the same model without serial numbers share one,
  // so a caller tells them apart by where they are connected.
  std::string identity() const {
    char product[8];
    snprintf(product, sizeof(product), "%04X", this->product);
    auto text = manufacturer + "-" + product;
    if (!serialText.empty()) {
      text += "-" + serialText;
    } else if (serialNumber) {
      char serial[12];
      snprintf(serial, sizeof(serial), "%08X", serialNumber);
      text += std::string("-") + serial;
    }
    return text;
  }
};

namespace edid {
constexpr size_t kBlock = 128;
constexpr uint8_t kHeader[8] = {0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00};
constexpr uint8_t kCtaExtension = 0x02;

inline bool summed(std::span<const uint8_t> block) {
  uint8_t sum = 0;
  for (auto byte : block) {
    sum += byte;
  }
  return sum == 0;
}

// A descriptor's text: up to 13 bytes, ended by a newline and padded with spaces.
inline std::string text(std::span<const uint8_t> descriptor) {
  std::string out;
  for (size_t index = 5; index < 18; ++index) {
    auto byte = descriptor[index];
    if (byte == '\n') {
      break;
    }
    out += ((byte >= 0x20) && (byte < 0x7f)) ? static_cast<char>(byte) : '?';
  }
  while (!out.empty() && (out.back() == ' ')) {
    out.pop_back();
  }
  return out;
}

// An 18-byte detailed timing descriptor, or nothing for a display descriptor (clock zero).
inline std::optional<Timing> timing(std::span<const uint8_t> descriptor) {
  auto clock = descriptor[0] | (descriptor[1] << 8);
  if (!clock) {
    return std::nullopt;
  }
  Timing timing;
  timing.pixelClockKhz = clock * 10u;
  timing.width = descriptor[2] | ((descriptor[4] & 0xf0) << 4);
  timing.horizontalTotal = timing.width + (descriptor[3] | ((descriptor[4] & 0x0f) << 8));
  timing.height = descriptor[5] | ((descriptor[7] & 0xf0) << 4);
  timing.verticalTotal = timing.height + (descriptor[6] | ((descriptor[7] & 0x0f) << 8));
  timing.horizontalSyncOffset = descriptor[8] | ((descriptor[11] & 0xc0) << 2);
  timing.horizontalSyncWidth = descriptor[9] | ((descriptor[11] & 0x30) << 4);
  timing.verticalSyncOffset = (descriptor[10] >> 4) | ((descriptor[11] & 0x0c) << 2);
  timing.verticalSyncWidth = (descriptor[10] & 0x0f) | ((descriptor[11] & 0x03) << 4);
  timing.widthMillimeters = descriptor[12] | ((descriptor[14] & 0xf0) << 4);
  timing.heightMillimeters = descriptor[13] | ((descriptor[14] & 0x0f) << 8);
  auto flags = descriptor[17];
  timing.interlaced = flags & 0x80;
  // Digital separate sync (bits 4 and 3 set) carries both polarities; anything else reads as
  // negative, which is what a display taking composite sync expects.
  if ((flags & 0x18) == 0x18) {
    timing.verticalSyncPositive = flags & 0x04;
    timing.horizontalSyncPositive = flags & 0x02;
  }
  if (!timing.width || !timing.height || (timing.horizontalTotal <= timing.width) ||
      (timing.verticalTotal <= timing.height)) {
    return std::nullopt;
  }
  return timing;
}

// What a CTA-861 extension's vendor data blocks say of HDMI: HDMI 1.4's (OUI 00-0C-03), whose
// eighth byte is the fastest TMDS clock in 5 MHz steps, and the HDMI Forum's (C4-5D-D8), whose
// sixth is the fastest TMDS character rate in the same steps and whose seventh's top bit says the
// sink has SCDC.
inline void ctaHdmi(std::span<const uint8_t> block, uint32_t &maxTmdsKhz, bool &scdc) {
  if ((block[0] != kCtaExtension) || (block[1] < 3)) {
    return;
  }
  size_t end = block[2];
  if (end > kBlock - 1) {
    return;
  }
  constexpr uint8_t kVendorTag = 3;
  constexpr uint32_t kStepKhz = 5000;
  uint32_t hdmi = 0;
  uint32_t forum = 0;
  for (size_t at = 4; at < end;) {
    auto tag = block[at] >> 5;
    size_t length = block[at] & 0x1f;
    if (at + 1 + length > end) {
      break;
    }
    auto data = block.subspan(at + 1, length);
    if ((tag == kVendorTag) && (length >= 3)) {
      auto oui = data[0] | (data[1] << 8) | (data[2] << 16);
      if ((oui == 0x000c03) && (length >= 7)) {
        hdmi = data[6] * kStepKhz;
      } else if ((oui == 0xc45dd8) && (length >= 6)) {
        forum = data[4] * kStepKhz;
        scdc = scdc || (data[5] & 0x80);
      }
    }
    at += 1 + length;
  }
  if (forum) {
    maxTmdsKhz = forum;
  } else if (hdmi && !maxTmdsKhz) {
    maxTmdsKhz = hdmi;
  }
}

// What a CTA-861 extension says of sound: its revision and, from revision 2, whether the display
// takes basic audio; its audio data blocks' short audio descriptors; its speaker allocation data
// block's first byte; and the latencies of HDMI 1.4's vendor block, whose eighth byte's top bit
// says its ninth and tenth hold them.
inline void ctaAudio(std::span<const uint8_t> block, EdidAudio &audio) {
  if ((block[0] != kCtaExtension) || (block[1] < 1)) {
    return;
  }
  audio.ctaRevision = block[1];
  if (block[1] < 2) {
    return;
  }
  constexpr uint8_t kBasicAudio = 0x40;
  audio.basic = audio.basic || (block[3] & kBasicAudio);
  if (block[1] < 3) {
    return;
  }
  size_t end = block[2];
  if (end > kBlock - 1) {
    return;
  }
  constexpr uint8_t kAudioTag = 1, kVendorTag = 3, kSpeakerTag = 4;
  constexpr uint8_t kLatencyPresent = 0x80;
  for (size_t at = 4; at < end;) {
    auto tag = block[at] >> 5;
    size_t length = block[at] & 0x1f;
    if (at + 1 + length > end) {
      break;
    }
    auto data = block.subspan(at + 1, length);
    if (tag == kAudioTag) {
      for (size_t offset = 0; offset + 3 <= length; offset += 3) {
        audio.descriptors.push_back({{data[offset], data[offset + 1], data[offset + 2]}});
      }
    } else if ((tag == kSpeakerTag) && (length >= 1)) {
      audio.speakersGiven = true;
      audio.speakers = data[0];
    } else if ((tag == kVendorTag) && (length >= 10) &&
               ((data[0] | (data[1] << 8) | (data[2] << 16)) == 0x000c03) &&
               (data[7] & kLatencyPresent)) {
      audio.videoLatency = data[8];
      audio.audioLatency = data[9];
    }
    at += 1 + length;
  }
}

// The 18-byte descriptors a CTA-861 extension block holds after its data blocks.
inline void ctaTimings(std::span<const uint8_t> block, std::vector<Timing> &timings) {
  if ((block[0] != kCtaExtension) || (block[1] < 3)) {
    return;
  }
  size_t start = block[2];
  if ((start < 4) || (start > kBlock - 1)) {
    return;
  }
  for (size_t at = start; at + 18 <= kBlock - 1; at += 18) {
    if (auto found = timing(block.subspan(at, 18))) {
      timings.push_back(*found);
    } else {
      break;
    }
  }
}
} // namespace edid

// Reads an EDID: its base block and any extension blocks after it. Nothing for bytes that are not
// one, or a base block whose checksum fails. An extension whose checksum fails, or that is missing
// from the bytes, is passed over, since the base block alone describes the display.
inline std::optional<Edid> parseEdid(std::span<const uint8_t> bytes) {
  using namespace edid;
  if (bytes.size() < kBlock) {
    return std::nullopt;
  }
  auto base = bytes.first(kBlock);
  for (size_t index = 0; index < sizeof(kHeader); ++index) {
    if (base[index] != kHeader[index]) {
      return std::nullopt;
    }
  }
  if (!summed(base)) {
    return std::nullopt;
  }

  Edid result;
  auto code = static_cast<uint16_t>((base[8] << 8) | base[9]);
  for (auto shift : {10, 5, 0}) {
    auto letter = (code >> shift) & 0x1f;
    result.manufacturer +=
        ((letter >= 1) && (letter <= 26)) ? static_cast<char>('A' + letter - 1) : '?';
  }
  result.product = static_cast<uint16_t>(base[10] | (base[11] << 8));
  result.serialNumber =
      base[12] | (base[13] << 8) | (base[14] << 16) | (static_cast<uint32_t>(base[15]) << 24);

  for (size_t at = 54; at < 126; at += 18) {
    auto descriptor = base.subspan(at, 18);
    if (auto found = timing(descriptor)) {
      result.timings.push_back(*found);
    } else if ((descriptor[0] == 0) && (descriptor[1] == 0) && (descriptor[2] == 0)) {
      if (descriptor[3] == 0xff) {
        result.serialText = text(descriptor);
      } else if (descriptor[3] == 0xfc) {
        result.name = text(descriptor);
      }
    }
  }

  constexpr size_t kVersion = 18;
  constexpr size_t kRevision = 19;
  constexpr size_t kVideoInput = 20;
  constexpr size_t kFeatures = 24;
  constexpr uint8_t kDigital = 0x80;
  constexpr uint8_t kFeatureYcbcr422 = 0x10;
  constexpr uint8_t kCtaYcbcr422 = 0x10;
  auto digital = (base[kVersion] == 1) && (base[kRevision] >= 3) && (base[kVideoInput] & kDigital);
  result.ycbcr422 = digital && (base[kRevision] >= 4) && (base[kFeatures] & kFeatureYcbcr422);

  auto extensions = base[126];
  for (size_t index = 1; index <= extensions; ++index) {
    if (bytes.size() < (index + 1) * kBlock) {
      break;
    }
    auto block = bytes.subspan(index * kBlock, kBlock);
    if (summed(block)) {
      ctaTimings(block, result.timings);
      ctaHdmi(block, result.maxTmdsKhz, result.scdc);
      ctaAudio(block, result.audio);
      if (digital && (block[0] == kCtaExtension) && (block[1] >= 2) && (block[3] & kCtaYcbcr422)) {
        result.ycbcr422 = true;
      }
    }
  }

  // The base block gives centimeters, or an aspect ratio with one of them zero. The preferred
  // timing's millimeters are taken where they agree with those to within a centimeter, since
  // some displays put centimeters or nothing there.
  uint32_t width = base[21] * 10u;
  uint32_t height = base[22] * 10u;
  if (width && height) {
    result.widthMillimeters = width;
    result.heightMillimeters = height;
    if (!result.timings.empty()) {
      const auto &preferred = result.timings.front();
      auto near = [](uint32_t measured, uint32_t rounded) {
        return (measured + 10 > rounded) && (measured < rounded + 10);
      };
      if (near(preferred.widthMillimeters, width) && near(preferred.heightMillimeters, height)) {
        result.widthMillimeters = preferred.widthMillimeters;
        result.heightMillimeters = preferred.heightMillimeters;
      }
    }
  }
  return result;
}
} // namespace desktop::display

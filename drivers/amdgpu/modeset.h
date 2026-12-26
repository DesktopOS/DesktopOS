/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU mode arithmetic
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "../displayport/dpcd.h"
#include "pixelformat.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <display/color.h>
#include <display/edid.h>
#include <optional>
#include <span>

// What a timing generator and an HDMI or DisplayPort stream encoder are given for a mode, worked
// out from the display's timing as amdgpu's display core does, and the display clock a pipe needs
// for it. Arithmetic only, so it is tested on the build machine against what amdgpu wrote for the
// laptop's panel and HDMI monitor (modeset_test.cpp). See Lighting a connector in the README.
namespace desktop::amdgpu {

// DCN 1.0's display clock in MHz for a pixel clock, as amdgpu's display mode library sizes it for
// one unscaled pipe: 0.5% for the PHY's spread spectrum and 1% ramping margin, rounded up. The
// laptop's 138.65 MHz panel gave the 141 MHz amdgpu set, and its 241.5 MHz monitor the 246 MHz.
inline uint32_t displayClockFor(uint32_t pixelClockKhz) {
  auto khz = uint64_t{pixelClockKhz} * 1005 * 101;
  return static_cast<uint32_t>((khz + 100000ull * 1000 - 1) / (100000ull * 1000));
}

// The timing generator's frame, as optc1_program_timing writes it: each total less one, the
// blanking measured from the start of sync, which starts each line and frame, and each sync's
// polarity as a register bit, set for negative. VCOUNT_INIT is VTG_CONTROL's, where the vertical
// counter starts.
struct TimingRegisters {
  uint32_t horizontalTotal = 0;
  uint32_t horizontalSync = 0;
  uint32_t horizontalBlank = 0;
  uint32_t horizontalSyncNegative = 0;
  uint32_t verticalTotal = 0;
  uint32_t verticalSync = 0;
  uint32_t verticalBlank = 0;
  uint32_t verticalSyncNegative = 0;
  uint32_t vcountInit = 0;
};

inline TimingRegisters timingRegisters(const display::Timing &timing) {
  // OTG_*_SYNC_A and OTG_*_BLANK_START_END hold a start in the low half and an end in the high.
  auto pair = [](uint32_t start, uint32_t end) { return start | (end << 16); };
  auto horizontalBlankEnd = timing.horizontalTotal - timing.width - timing.horizontalSyncOffset;
  auto verticalBlankEnd = timing.verticalTotal - timing.height - timing.verticalSyncOffset;
  auto verticalBlankStart = verticalBlankEnd + timing.height;
  TimingRegisters registers;
  registers.horizontalTotal = timing.horizontalTotal - 1;
  registers.horizontalSync = pair(0, timing.horizontalSyncWidth);
  registers.horizontalBlank = pair(horizontalBlankEnd + timing.width, horizontalBlankEnd);
  registers.horizontalSyncNegative = timing.horizontalSyncPositive ? 0 : 1;
  registers.verticalTotal = timing.verticalTotal - 1;
  registers.verticalSync = pair(0, timing.verticalSyncWidth);
  registers.verticalBlank = pair(verticalBlankStart, verticalBlankEnd);
  registers.verticalSyncNegative = timing.verticalSyncPositive ? 0 : 1;
  registers.vcountInit = verticalBlankStart;
  return registers;
}

// The mode a timing generator holds, from its registers as timingRegisters lays them out, with
// the pixel clock it runs at: how firmware lit the panel, for working out what it needs beside
// another display. Each field holds 15 bits.
inline display::Timing timingOf(const TimingRegisters &registers, uint32_t pixelClockKhz) {
  constexpr uint32_t kField = 0x7fff;
  auto low = [](uint32_t value) { return value & kField; };
  auto high = [](uint32_t value) { return (value >> 16) & kField; };
  display::Timing timing;
  timing.pixelClockKhz = pixelClockKhz;
  timing.horizontalTotal = low(registers.horizontalTotal) + 1;
  timing.verticalTotal = low(registers.verticalTotal) + 1;
  auto horizontalBlankStart = low(registers.horizontalBlank);
  auto verticalBlankStart = low(registers.verticalBlank);
  timing.width = horizontalBlankStart - high(registers.horizontalBlank);
  timing.height = verticalBlankStart - high(registers.verticalBlank);
  timing.horizontalSyncOffset = timing.horizontalTotal - horizontalBlankStart;
  timing.verticalSyncOffset = timing.verticalTotal - verticalBlankStart;
  timing.horizontalSyncWidth = high(registers.horizontalSync) - low(registers.horizontalSync);
  timing.verticalSyncWidth = high(registers.verticalSync) - low(registers.verticalSync);
  timing.horizontalSyncPositive = !(registers.horizontalSyncNegative & 1);
  timing.verticalSyncPositive = !(registers.verticalSyncNegative & 1);
  return timing;
}

// The fastest TMDS character rate HDMI sends without scrambling, in kHz; past it, HDMI 2.0
// scrambles, with the sink told so through its SCDC registers.
inline constexpr uint32_t kTmdsUnscrambledKhz = 340'000;

// The TMDS character rate for a mode in a format: the pixel clock, or in deep color as much faster
// as its pixels are longer.
inline uint32_t tmdsCharacterKhz(uint32_t pixelClockKhz, const PixelFormat &format) {
  return static_cast<uint32_t>(uint64_t{pixelClockKhz} * format.bits / 8);
}

// The format an HDMI display is sent `timing` in: RGB at 10 bits a component if `deep`, or at 8,
// the deeper whose character rate is within `limitKhz`, or any for zero, and past 340 MHz goes only
// to a sink with SCDC. None if 8 bits are not.
inline std::optional<PixelFormat> tmdsFormatFor(const display::Timing &timing, uint32_t limitKhz,
                                                bool scdc, bool deep) {
  for (auto bits : {10u, 8u}) {
    PixelFormat format{Encoding::kRgb, bits};
    auto rate = tmdsCharacterKhz(timing.pixelClockKhz, format);
    if (((bits == 8) || deep) && (!limitKhz || (rate <= limitKhz)) &&
        ((rate <= kTmdsUnscrambledKhz) || scdc)) {
      return format;
    }
  }
  return std::nullopt;
}

// A DisplayPort stream encoder's main stream attributes for a picture, as
// enc1_stream_encoder_dp_set_stream_attribute writes them: DP_PIXEL_FORMAT (the encoding and the
// depth), DP_MSA_COLORIMETRY (MISC0: the bits a color with unsynchronized clocks, and for YCbCr
// 4:2:2 BT.709's colorimetry, as amdgpu's overwrite leaves it), DP_MSA_MISC (MISC1, which in HDR
// leaves both to the VSC packet, colorimetryPacket), then DP_MSA_TIMING_PARAM1 to 4: the totals,
// where the active picture starts counted from the start of sync, each sync's width and polarity
// (set for negative), and the active size.
struct StreamAttributes {
  uint32_t pixelFormat = 0;
  uint32_t colorimetry = 0;
  uint32_t misc = 0;
  uint32_t timing[4] = {};
};

inline StreamAttributes dpStreamAttributes(const display::Timing &timing,
                                           const Signal &signal = {}) {
  constexpr uint32_t kPixelEncodingYcbcr422 = 1;
  // MISC0's YCbCr 4:2:2 (bits 2:1 at 1), CTA (limited) range (bit 3) and BT.709 (bit 4).
  constexpr uint32_t kMisc0Ycbcr422Bt709 = 0x1au << 24;
  constexpr uint32_t kMisc1UsesVsc = 0x40;
  auto ycbcr422 = signal.format.encoding == Encoding::kYcbcr422;
  // DP_COMPONENT_DEPTH's and MISC0's code for the depth: 1 for 8 bits, 2 for 10.
  auto depth = signal.format.bits == 10 ? 2u : 1u;
  auto horizontalStart = timing.horizontalTotal - timing.width - timing.horizontalSyncOffset;
  auto verticalStart = timing.verticalTotal - timing.height - timing.verticalSyncOffset;
  StreamAttributes attributes;
  attributes.pixelFormat = (depth << 24) | (ycbcr422 ? kPixelEncodingYcbcr422 : 0);
  attributes.colorimetry =
      (depth << (24 + 5)) | (ycbcr422 && !signal.hdr ? kMisc0Ycbcr422Bt709 : 0);
  attributes.misc = signal.hdr ? kMisc1UsesVsc : 0;
  attributes.timing[0] = (timing.horizontalTotal << 16) | timing.verticalTotal;
  attributes.timing[1] = (horizontalStart << 16) | verticalStart;
  attributes.timing[2] = (uint32_t{!timing.horizontalSyncPositive} << 31) |
                         (timing.horizontalSyncWidth << 16) |
                         (uint32_t{!timing.verticalSyncPositive} << 15) | timing.verticalSyncWidth;
  attributes.timing[3] = (timing.width << 16) | timing.height;
  return attributes;
}

// A packet the stream encoder sends on every frame, an HDMI InfoFrame or a DisplayPort secondary
// data packet, laid out as AFMT_GENERIC_HDR and AFMT_GENERIC_0 to _7 take it: the header bytes,
// then the payload, four bytes a register, little-endian.
struct InfoPacket {
  uint32_t header = 0;
  uint32_t payload[8] = {};
};

inline InfoPacket infoPacket(const std::array<uint8_t, 4> &header,
                             const std::array<uint8_t, 32> &payload) {
  auto word = [](const uint8_t *bytes) {
    return bytes[0] | (bytes[1] << 8) | (bytes[2] << 16) | (static_cast<uint32_t>(bytes[3]) << 24);
  };
  InfoPacket packet;
  packet.header = word(header.data());
  for (unsigned index = 0; index < 8; ++index) {
    packet.payload[index] = word(payload.data() + 4 * index);
  }
  return packet;
}

// An HDMI InfoFrame of a type and version, whose payload is in `bytes` from the second: the first
// is its checksum, which makes every byte sum to zero.
inline InfoPacket infoFrame(uint8_t type, uint8_t version, uint8_t length,
                            std::array<uint8_t, 32> bytes) {
  auto sum = static_cast<uint8_t>(type + version + length);
  for (auto byte : bytes) {
    sum = static_cast<uint8_t>(sum + byte);
  }
  bytes[0] = static_cast<uint8_t>(0x100 - sum);
  return infoPacket({type, version, length, 0}, bytes);
}

// An HDMI AVI InfoFrame as set_avi_info_frame fills it for an RGB picture. It says the picture is
// RGB, underscanned, at its own aspect ratio, with bars past every edge, as amdgpu says; no VIC,
// since amdgpu gives one only to CTA-861 modes, and the laptop's monitor's is not one. In HDR it
// says the colors are BT.2020's, and to a display that takes it, that they have the full range.
inline InfoPacket aviInfoFrame(const display::Timing &timing, const Signal &signal = {}) {
  std::array<uint8_t, 32> bytes{};
  // PB1: RGB, active format present, both bars valid, underscanned. PB2: no colorimetry or
  // picture aspect, the active format the same as the picture. PB3: IT content.
  bytes[1] = 0x1e;
  bytes[2] = 0x08;
  bytes[3] = 0x80;
  if (signal.hdr) {
    // PB2's colorimetry (bits 7:6) is PB3's extended one (bits 6:4), BT.2020 RGB, and PB3's RGB
    // range (bits 3:2) full.
    bytes[2] |= 3 << 6;
    bytes[3] |= 6 << 4;
    bytes[3] |= signal.rangeSelectable ? 2 << 2 : 0;
  }
  // The bars: none at the top or left, and the bottom and right ones starting past the frame.
  auto bottom = timing.verticalTotal + 1;
  auto right = timing.horizontalTotal + 1;
  bytes[8] = static_cast<uint8_t>(bottom);
  bytes[9] = static_cast<uint8_t>(bottom >> 8);
  bytes[12] = static_cast<uint8_t>(right);
  bytes[13] = static_cast<uint8_t>(right >> 8);
  return infoFrame(0x82, 2, 13, bytes);
}

// CTA-861.3's static metadata of type 1 for an HDR10 picture, which its InfoFrame and DisplayPort's
// packet both carry: that it is PQ, the primaries and white its colors stay within, the brightest
// and darkest it was made for and the brightest pixel in it, all what the display itself was read
// to take, since that is what the compositor fits every picture to. The brightest a whole frame is
// on average is zero, unknown.
inline constexpr size_t kHdrMetadataSize = 26;

inline std::array<uint8_t, kHdrMetadataSize> hdrMetadata(const display::color::HdrDisplay &hdr) {
  std::array<uint8_t, kHdrMetadataSize> bytes{};
  constexpr uint8_t kEotfPq = 2;
  bytes[0] = kEotfPq;
  size_t at = 2;
  auto put = [&bytes, &at](double value) {
    auto word = static_cast<uint16_t>(std::lround(std::clamp(value, 0.0, 65535.0)));
    bytes[at++] = static_cast<uint8_t>(word);
    bytes[at++] = static_cast<uint8_t>(word >> 8);
  };
  const auto &primaries = hdr.primaries;
  for (const auto &point : {primaries.red, primaries.green, primaries.blue, primaries.white}) {
    // In steps of 0.00002.
    put(point.x * 50000);
    put(point.y * 50000);
  }
  put(hdr.peak);
  // In steps of 0.0001 cd/m².
  put(hdr.black * 10000);
  put(hdr.peak);
  put(0);
  return bytes;
}

// The Dynamic Range and Mastering InfoFrame that carries it over HDMI.
inline InfoPacket hdrInfoFrame(const display::color::HdrDisplay &hdr) {
  std::array<uint8_t, 32> bytes{};
  std::ranges::copy(hdrMetadata(hdr), bytes.begin() + 1);
  return infoFrame(0x87, 1, kHdrMetadataSize, bytes);
}

// The packet that carries it over DisplayPort, as fill_hdr_info_packet lays it out: the InfoFrame's
// type and a secondary data packet's header, then its version and length ahead of the metadata.
inline InfoPacket hdrPacket(const display::color::HdrDisplay &hdr) {
  std::array<uint8_t, 32> bytes{};
  bytes[0] = 1;
  bytes[1] = kHdrMetadataSize;
  std::ranges::copy(hdrMetadata(hdr), bytes.begin() + 2);
  return infoPacket({0, 0x87, 0x1d, 0x13 << 2}, bytes);
}

// DisplayPort's VSC packet, revision 5, as mod_build_vsc_infopacket makes it to say how the pixels
// are encoded and that their colors are BT.2020's, which the main stream attributes cannot.
inline InfoPacket colorimetryPacket(const PixelFormat &format) {
  std::array<uint8_t, 32> bytes{};
  constexpr uint8_t kLimitedRange = 0x80;
  auto ycbcr422 = format.encoding == Encoding::kYcbcr422;
  // The encoding, 0 for RGB or 2 for YCbCr 4:2:2, and BT.2020 among its colorimetries.
  bytes[16] = ycbcr422 ? 0x27 : 0x06;
  bytes[17] = static_cast<uint8_t>((format.bits == 10 ? 2 : 1) | (ycbcr422 ? kLimitedRange : 0));
  return infoPacket({0, 0x07, 0x05, 0x13}, bytes);
}
} // namespace desktop::amdgpu

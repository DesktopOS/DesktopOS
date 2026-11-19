/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU mode arithmetic
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "dpcd.h"

#include <cstdint>
#include <display/edid.h>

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

// A DisplayPort stream encoder's main stream attributes for a picture at 8 bits a component, as
// enc1_stream_encoder_dp_set_stream_attribute writes them: DP_PIXEL_FORMAT (the encoding and the
// depth), DP_MSA_COLORIMETRY (MISC0: 8 bits a color with unsynchronized clocks, and for YCbCr 4:2:2
// BT.709's colorimetry, as amdgpu's overwrite leaves it), DP_MSA_MISC, then DP_MSA_TIMING_PARAM1 to
// 4: the totals, where the active picture starts counted from the start of sync, each sync's width
// and polarity (set for negative), and the active size.
struct StreamAttributes {
  uint32_t pixelFormat = 0;
  uint32_t colorimetry = 0;
  uint32_t misc = 0;
  uint32_t timing[4] = {};
};

inline StreamAttributes dpStreamAttributes(const display::Timing &timing,
                                           dp::Encoding encoding = dp::Encoding::kRgb) {
  constexpr uint32_t kComponentDepth8 = 1u << 24;
  constexpr uint32_t kPixelEncodingYcbcr422 = 1;
  constexpr uint32_t kMisc0Depth8 = 0x20u << 24;
  // MISC0's YCbCr 4:2:2 (bits 2:1 at 1), CTA (limited) range (bit 3) and BT.709 (bit 4).
  constexpr uint32_t kMisc0Ycbcr422Bt709 = 0x1au << 24;
  auto ycbcr422 = encoding == dp::Encoding::kYcbcr422;
  auto horizontalStart = timing.horizontalTotal - timing.width - timing.horizontalSyncOffset;
  auto verticalStart = timing.verticalTotal - timing.height - timing.verticalSyncOffset;
  StreamAttributes attributes;
  attributes.pixelFormat = kComponentDepth8 | (ycbcr422 ? kPixelEncodingYcbcr422 : 0);
  attributes.colorimetry = kMisc0Depth8 | (ycbcr422 ? kMisc0Ycbcr422Bt709 : 0);
  attributes.timing[0] = (timing.horizontalTotal << 16) | timing.verticalTotal;
  attributes.timing[1] = (horizontalStart << 16) | verticalStart;
  attributes.timing[2] = (uint32_t{!timing.horizontalSyncPositive} << 31) |
                         (timing.horizontalSyncWidth << 16) |
                         (uint32_t{!timing.verticalSyncPositive} << 15) | timing.verticalSyncWidth;
  attributes.timing[3] = (timing.width << 16) | timing.height;
  return attributes;
}

// An HDMI AVI InfoFrame as set_avi_info_frame fills it for an RGB picture, laid out as
// AFMT_GENERIC_HDR and AFMT_GENERIC_0 to _7 take it: the header bytes, then the checksum and
// payload, four bytes a register, little-endian. It says the picture is RGB, underscanned, at its
// own aspect ratio, with bars past every edge, as amdgpu says; no VIC, since amdgpu gives one only
// to CTA-861 modes, and the laptop's monitor's is not one.
struct InfoFrame {
  uint32_t header = 0;
  uint32_t payload[8] = {};
};

inline InfoFrame aviInfoFrame(const display::Timing &timing) {
  constexpr uint8_t kType = 0x82;
  constexpr uint8_t kVersion = 2;
  constexpr uint8_t kLength = 13;
  uint8_t bytes[32] = {};
  // PB1: RGB, active format present, both bars valid, underscanned. PB2: no colorimetry or
  // picture aspect, the active format the same as the picture. PB3: IT content.
  bytes[1] = 0x1e;
  bytes[2] = 0x08;
  bytes[3] = 0x80;
  // The bars: none at the top or left, and the bottom and right ones starting past the frame.
  auto bottom = timing.verticalTotal + 1;
  auto right = timing.horizontalTotal + 1;
  bytes[8] = static_cast<uint8_t>(bottom);
  bytes[9] = static_cast<uint8_t>(bottom >> 8);
  bytes[12] = static_cast<uint8_t>(right);
  bytes[13] = static_cast<uint8_t>(right >> 8);
  uint8_t sum = kType + kVersion + kLength;
  for (auto byte : bytes) {
    sum = static_cast<uint8_t>(sum + byte);
  }
  bytes[0] = static_cast<uint8_t>(0x100 - sum);

  InfoFrame frame;
  frame.header = kType | (kVersion << 8) | (kLength << 16);
  for (unsigned index = 0; index < 8; ++index) {
    frame.payload[index] = bytes[4 * index] | (bytes[4 * index + 1] << 8) |
                           (bytes[4 * index + 2] << 16) |
                           (static_cast<uint32_t>(bytes[4 * index + 3]) << 24);
  }
  return frame;
}
} // namespace desktop::amdgpu

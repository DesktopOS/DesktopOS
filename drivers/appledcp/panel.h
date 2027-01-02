/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What a Mac's built-in display is
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <display/color.h>
#include <display/edid.h>
#include <iterator>

namespace desktop::apple_dcp {
// How large what holds the camera is, in pixels, in the middle of the first rows of the panel. The
// 14-inch and the 16-inch model have the same, which is about 370 wide and 64 high. The devicetree
// says that there is one, and how many rows macOS's menu bar takes beside it, which is ten more.
constexpr uint32_t kCameraWidth = 384;
constexpr uint32_t kCameraHeight = 64;

// How often the panel shows a picture at most, in thousandths of a Hz, and how seldom with variable
// refresh, which the mode that is as fast has. The coprocessor does not say so of a built-in panel.
constexpr uint32_t kFastestRefresh = 120000;
constexpr uint32_t kSlowestRefresh = 24000;

// An EDID for the panel, which has none of its own: its size, that it takes ten bits a component
// and that it shows Display P3, as the panels of these machines do. Without a name or a serial
// number, and without a timing, since none an EDID can hold is as fast as the panel's.
constexpr std::array<uint8_t, display::edid::kBlock> panelEdid(uint32_t widthMillimeters,
                                                               uint32_t heightMillimeters) {
  std::array<uint8_t, display::edid::kBlock> edid{};
  for (size_t i = 0; i < std::size(display::edid::kHeader); ++i) {
    edid[i] = display::edid::kHeader[i];
  }

  // The maker, three letters of five bits each.
  constexpr uint16_t kMaker = (('A' - '@') << 10) | (('P' - '@') << 5) | ('P' - '@');
  edid[8] = kMaker >> 8;
  edid[9] = kMaker & 0xff;
  edid[17] = 2021 - 1990;
  edid[18] = 1;
  edid[19] = 4;
  edid[20] = 0xb5; // digital, ten bits a component, over DisplayPort
  edid[21] = static_cast<uint8_t>((widthMillimeters + 5) / 10);
  edid[22] = static_cast<uint8_t>((heightMillimeters + 5) / 10);
  edid[23] = 220 - 100;

  // Each coordinate in 1024ths: the two lowest bits of all of them, then the eight others of each.
  const auto &shows = display::color::kDisplayP3;
  const double points[] = {shows.red.x,  shows.red.y,  shows.green.x, shows.green.y,
                           shows.blue.x, shows.blue.y, shows.white.x, shows.white.y};
  for (size_t i = 0; i < std::size(points); ++i) {
    auto share = static_cast<uint32_t>(points[i] * 1024 + 0.5);
    edid[25 + i / 4] |= static_cast<uint8_t>((share & 3) << (6 - 2 * (i % 4)));
    edid[27 + i] = static_cast<uint8_t>(share >> 2);
  }

  // No standard timings, and four descriptors that say nothing.
  for (size_t at = 38; at < 54; ++at) {
    edid[at] = 1;
  }
  for (size_t at = 54; at < 126; at += 18) {
    edid[at + 3] = 0x10;
  }
  uint8_t sum = 0;
  for (auto byte : edid) {
    sum = static_cast<uint8_t>(sum + byte);
  }
  edid[127] = static_cast<uint8_t>(0x100 - sum);
  return edid;
}
} // namespace desktop::apple_dcp

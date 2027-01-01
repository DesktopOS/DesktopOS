/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   How bright a Mac's panel is
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <algorithm>
#include <bit>
#include <cstdint>

namespace desktop::apple_dcp {
// The dimmest and the brightest the panel is set to, in cd/m².
constexpr uint32_t kDimmest = 2;
constexpr uint32_t kBrightest = 500;

constexpr uint64_t kMostLevel = 65535;

// What the coprocessor is given for the panel to be as bright as level `level` of
// Output.brightness, where the light rises evenly with the level. It is the light in cd/m² as a
// power of two, whose exponent less one is the highest four bits, and how far it is from there to
// the next.
constexpr uint32_t lightFor(uint16_t level) {
  constexpr unsigned kFraction = 28;

  // In parts of 65536.
  auto light =
      (uint64_t{kDimmest} << 16) + (uint64_t{level} * (kBrightest - kDimmest) << 16) / kMostLevel;
  auto exponent = static_cast<unsigned>(std::bit_width(light >> 16)) - 1;
  auto beyond = light - (uint64_t{1} << (16 + exponent));
  return static_cast<uint32_t>((uint64_t{exponent - 1} << kFraction) +
                               ((beyond << kFraction) >> (16 + exponent)));
}

// The level of a light in cd/m².
constexpr uint16_t levelOf(uint32_t light) {
  auto above = std::clamp(light, kDimmest, kBrightest) - kDimmest;
  return static_cast<uint16_t>(above * kMostLevel / (kBrightest - kDimmest));
}
} // namespace desktop::apple_dcp

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel display core clock choices
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <algorithm>
#include <bit>
#include <cstdint>
#include <optional>
#include <vector>

// The display's core clock (CDCLK) on display 30.02, as Linux's intel_cdclk.c chooses and changes
// it (xe3lpd_cdclk_table): a PLL at 38.4 MHz times a ratio, halved, and below its slowest speed
// squashed by a waveform that lets that many of every sixteen cycles through. Arithmetic only, so
// it is tested on the build machine (display_test.cpp).
namespace desktop::intel_gpu::cdclk {

inline constexpr uint32_t kReferenceKhz = 38'400;
inline constexpr uint32_t kSlowestRatio = 16;
inline constexpr uint16_t kWhole = 0xffff;
// The fastest display 30.02 runs (intel_update_max_cdclk), and the fastest pixel clock a pipe takes
// at any (intel_max_uncompressed_dotclock).
inline constexpr uint32_t kFastestKhz = 480'000;
inline constexpr uint32_t kFastestPixelClockKhz = 937'500;

struct Setting {
  uint8_t ratio = 0;
  uint16_t waveform = kWhole;

  bool operator==(const Setting &) const = default;
  uint32_t vcoKhz() const { return kReferenceKhz * ratio; }
  uint32_t khz() const {
    return vcoKhz() / 2 * static_cast<uint32_t>(std::popcount(waveform)) / 16;
  }
};

// The slowest setting of at least `khz`, or nothing past the fastest.
inline std::optional<Setting> atLeast(uint32_t khz) {
  constexpr uint16_t kWaveforms[] = {0xaaaa, 0xad5a, 0xb6b6, 0xdbb6, 0xeeee,
                                     0xf7de, 0xfefe, 0xfffe, kWhole};
  if (khz > kFastestKhz) {
    return std::nullopt;
  }
  for (auto waveform : kWaveforms) {
    if (Setting setting{kSlowestRatio, waveform}; setting.khz() >= khz) {
      return setting;
    }
  }
  constexpr auto kStep = kReferenceKhz / 2;
  return Setting{static_cast<uint8_t>((khz + kStep - 1) / kStep), kWhole};
}

// What a pipe showing pixels at `pixelClockKhz` needs: it takes two a clock.
constexpr uint32_t forPixelClock(uint32_t pixelClockKhz) { return (pixelClockKhz + 1) / 2; }

// The settings to go through from `from` to `to`, the last being `to`: one change at a time of the
// PLL or the waveform, a waveform that lets more through before the PLL and one that lets less
// through after it (cdclk_compute_crawl_and_squash_midpoint). Empty where they are the same.
inline std::vector<Setting> steps(const Setting &from, const Setting &to) {
  if (from == to) {
    return {};
  }
  if ((from.ratio == to.ratio) || (from.waveform == to.waveform)) {
    return {to};
  }
  auto more = std::popcount(to.waveform) > std::popcount(from.waveform);
  return {more ? Setting{from.ratio, to.waveform} : Setting{to.ratio, from.waveform}, to};
}
} // namespace desktop::intel_gpu::cdclk

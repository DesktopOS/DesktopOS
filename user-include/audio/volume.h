#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

// How loud a volume a person sets is. See services/audio.md#master-volume.
namespace desktop::audio {

// The Q16 gain for a volume percentage, as the master volume and a player's own volume are set.
// Loudness is heard as a ratio, so the percentage is a position on a decibel scale: 100 is unity,
// each percent below it is kVolumeRange / 100 dB quieter, and zero is silent.
inline constexpr double kVolumeRange = 50;
inline uint32_t gainOf(double percent) {
  if (!(percent > 0)) {
    return 0;
  }
  auto decibels = (std::min(percent, 100.0) - 100) * kVolumeRange / 100;
  return static_cast<uint32_t>(std::lround(65536 * std::pow(10.0, decibels / 20)));
}
} // namespace desktop::audio

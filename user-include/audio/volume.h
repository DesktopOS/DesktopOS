#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

// How loud a volume a person sets is. See services/audio.md#master-volume.
namespace desktop::audio {

// Loudness is heard as a ratio, so a volume percentage is a position on a decibel scale: 100 is
// unity, each percent below it is kVolumeRange / 100 dB quieter, and zero is silent.
inline constexpr double kVolumeRange = 50;

// The decibels a volume percentage is below unity, as an output that takes the master volume
// itself is given it: negative infinity at zero and below.
inline double decibelsOf(double percent) {
  if (!(percent > 0)) {
    return -HUGE_VAL;
  }
  return (std::min(percent, 100.0) - 100) * kVolumeRange / 100;
}

// The volume percentage that many decibels below unity are.
inline double percentOf(double decibels) {
  return std::clamp(100 + decibels * 100 / kVolumeRange, 0.0, 100.0);
}

// The Q16 gain for a volume percentage, as the master volume and a player's own volume are set.
inline uint32_t gainOf(double percent) {
  if (!(percent > 0)) {
    return 0;
  }
  return static_cast<uint32_t>(std::lround(65536 * std::pow(10.0, decibelsOf(percent) / 20)));
}
} // namespace desktop::audio

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The amplifier of a Mac's speaker
 *   Desktop Drivers
 **********************************************************/
#include "amplifier.h"

#include <cmath>

namespace desktop::apple_sound::amplifier {
namespace {
constexpr uint8_t kEveryBit = 0xff;

// The least it makes of full scale, in decibels over a volt, each step above which is half of one.
constexpr double kLeastGain = 11;
constexpr unsigned kGainShift = 1;

// What it leaves out, by the lowest frequency it lets through.
constexpr double kLowest[] = {0, 2, 50, 100, 200, 400, 800};

// Where one that measures says so, in bytes of a frame, and whether it does.
constexpr uint8_t kMeasures = 1u << 6;
constexpr unsigned kMeasuredBytes = 2;

uint8_t gainOf(const speakers::Machine &machine) {
  return static_cast<uint8_t>(std::lround((machine.gain - kLeastGain) * 2) << kGainShift);
}

uint8_t lowestOf(const speakers::Speaker &speaker) {
  uint8_t which = 0;
  while ((which + 1u < std::size(kLowest)) && (kLowest[which] < speaker.lowest)) {
    ++which;
  }
  return which;
}

// The bytes of a frame in which the speakers of one side are measured, a bit for each.
uint32_t measuredBytes(const speakers::Machine &machine, unsigned side) {
  uint32_t bytes = 0;
  for (const auto &speaker : machine.speakers) {
    if (speaker.side == side) {
      bytes |= (3u << (speaker.amps * kMeasuredBytes)) | (3u << (speaker.volts * kMeasuredBytes));
    }
  }
  return bytes;
}
} // namespace

std::vector<Setting> vital(const speakers::Machine &machine, size_t speaker) {
  const auto &which = machine.speakers[speaker];
  auto slot = static_cast<uint8_t>(speaker);
  return {
      {0, kPower, kEveryBit, static_cast<uint8_t>(Power::kOff)},
      {0, 0x03, 0x3f, gainOf(machine)},
      {0, 0x04, 0x07, lowestOf(which)},
      {0, 0x08, 0x2f, 0x08}, // 48 kHz
      {0, 0x09, 0x3f, 0x03}, // I2S, and a bit is read as the clock falls
      {0, 0x0a, 0x3f, 0x1e}, // one slot of 32 bits, all of which count
      {0, 0x0c, kEveryBit, static_cast<uint8_t>((slot << 4) | slot)},
      {0, 0x0d, 0x01, 0x00}, // and sent as it rises
      {0, 0x0e, 0x7f, static_cast<uint8_t>(kMeasures | (which.volts * kMeasuredBytes))},
      {0, 0x0f, 0x7f, static_cast<uint8_t>(kMeasures | (which.amps * kMeasuredBytes))},
      {0, 0x1a, kEveryBit, 0x00}, // no quieter than that
  };
}

std::vector<Setting> others(const speakers::Machine &machine, size_t speaker) {
  std::vector<Setting> settings{
      {0, 0x06, 0x30, 0x00}, // after too much current or heat it stays off
      {0, 0x35, kEveryBit, 0xb0}, {0, 0x6b, kEveryBit, 0x41}, {0, 0x76, kEveryBit, 0x00},
      {1, 0x33, kEveryBit, 0x80}, {1, 0x37, kEveryBit, 0x3a},
  };
  constexpr uint8_t kBattery[] = {0x01, 0x32, 0x02, 0x22, 0x83, 0x2d, 0x80, 0x02,
                                  0x06, 0x32, 0x46, 0x30, 0x02, 0x06, 0x38, 0x40,
                                  0x30, 0x02, 0x06, 0x3e, 0x37, 0x30, 0xff, 0xe6};
  uint8_t address = 0x1d;
  for (auto value : kBattery) {
    settings.push_back({0, address++, kEveryBit, value});
  }

  // The two sides' measurements arrive as one, so the first of each side says zero where the other
  // side's go.
  const auto &which = machine.speakers[speaker];
  auto first = true;
  for (size_t i = 0; i < speaker; ++i) {
    first = first && (machine.speakers[i].side != which.side);
  }
  auto zero = first ? measuredBytes(machine, 1 - which.side) : 0;
  for (unsigned byte = 0; byte < 4; ++byte) {
    settings.push_back({1, static_cast<uint8_t>(0x3d + byte), kEveryBit,
                        static_cast<uint8_t>(zero >> (byte * 8))});
  }
  settings.push_back({1, 0x45, 0x80, static_cast<uint8_t>(first ? 0x80 : 0x00)});
  return settings;
}

// Page 6 takes four bytes as one value and then steps on by itself, so that what is written to 0x16
// the second time ends up in 0x1a.
std::span<const Setting> sequence() {
  static constexpr Setting kSequence[] = {
      {0x06, 0x14, kEveryBit, 0x00}, {0x06, 0x15, kEveryBit, 0x13}, {0x06, 0x16, kEveryBit, 0x52},
      {0x06, 0x17, kEveryBit, 0x00}, {0x06, 0x18, kEveryBit, 0xe4}, {0x06, 0x19, kEveryBit, 0x0c},
      {0x06, 0x16, kEveryBit, 0xaa}, {0x06, 0x1b, kEveryBit, 0x00}, {0x06, 0x1c, kEveryBit, 0x12},
      {0x06, 0x1d, kEveryBit, 0xa0}, {0x06, 0x1e, kEveryBit, 0xd8}, {0x06, 0x1f, kEveryBit, 0x00},
      {0xfd, 0x0d, kEveryBit, 0x0d}, {0xfd, 0x6c, kEveryBit, 0x02}, {0xfd, 0x6d, kEveryBit, 0x0f},
      {0xfd, 0x0d, kEveryBit, 0x00},
  };
  return kSequence;
}

std::span<const Fault> faults() {
  static constexpr Fault kFaults[] = {
      {0x49, 1u << 0, "it is too hot"},
      {0x49, 1u << 1, "it gave too much current"},
      {0x4a, 1u << 6, "its own settings are damaged"},
      {0x4b, 1u << 5, "it gets too little voltage"},
  };
  return kFaults;
}
} // namespace desktop::apple_sound::amplifier

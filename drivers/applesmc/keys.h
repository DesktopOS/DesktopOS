/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What the keys of a Mac's SMC say
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

// The values of the system management controller's keys, and what they come to. Kept apart from the
// driver so it can be tested on the build machine. See drivers/README.md#a-macs-smc.
namespace desktop::apple_smc {
// A key, or the type of its value, which are four letters each.
constexpr uint32_t letters(const char (&name)[5]) {
  return (uint32_t{static_cast<uint8_t>(name[0])} << 24) |
         (uint32_t{static_cast<uint8_t>(name[1])} << 16) |
         (uint32_t{static_cast<uint8_t>(name[2])} << 8) | static_cast<uint8_t>(name[3]);
}
std::optional<uint32_t> letters(const std::string &name);

// A key's value as the SMC gives it: the least significant byte of a number first.
struct Value {
  uint32_t type = 0;
  std::vector<uint8_t> bytes;
};

// A value that is a number. Nothing for one of another type, or whose size is not its type's.
std::optional<int64_t> whole(const Value &value);

// The same in thousandths, for one that may have a fraction.
std::optional<int64_t> thousandths(const Value &value);

// The keys a battery's state is in, which stay empty for those the SMC does not have.
struct BatteryKeys {
  std::optional<int64_t> percent;     // BUIC
  std::optional<int64_t> remaining;   // B0RM, mAh, in either order of its two bytes
  std::optional<int64_t> full;        // B0FC, mAh
  std::optional<int64_t> design;      // B0DC, mAh
  std::optional<int64_t> millivolts;  // B0AV
  std::optional<int64_t> milliamps;   // B0AC, less than zero as the battery is used
  std::optional<int64_t> cycles;      // B0CT
  std::optional<int64_t> untilEmpty;  // B0TE, minutes, or 0xffff
  std::optional<int64_t> untilFull;   // B0TF, minutes, or 0xffff
  std::optional<int64_t> almostEmpty; // BCF0
};

// As services/power/power.capnp has it.
struct Battery {
  bool charging = false;
  bool discharging = false;
  bool critical = false;
  uint32_t remaining = 0;
  uint32_t lastFull = 0;
  uint32_t designCapacity = 0;
  uint8_t percent = 255;
  uint32_t rate = 0;
  uint32_t seconds = 0;
  uint32_t voltage = 0;
  uint32_t cycles = 0;
};

// Nothing where the keys describe no battery.
std::optional<Battery> batteryFrom(const BatteryKeys &keys);

// What the SMC says of its own accord.
enum class Notice { kOther, kPowerButton, kLid, kPower };

// The one in a message, of which the upper half says what happened.
Notice noticeIn(uint64_t message);

// The time since the epoch, in nanoseconds, from the SMC's clock and what is to be added to it,
// both in 32768ths of a second and 48 bits long.
uint64_t timeFrom(uint64_t clock, uint64_t offset);
} // namespace desktop::apple_smc

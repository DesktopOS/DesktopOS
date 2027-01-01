/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What the keys of a Mac's SMC say
 *   Desktop Drivers
 **********************************************************/
#include "keys.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdlib>

namespace desktop::apple_smc {
namespace {
struct Whole {
  uint32_t type;
  size_t size;
  bool isSigned;
};
constexpr Whole kWhole[] = {
    {letters("ui8 "), 1, false}, {letters("ui16"), 2, false}, {letters("ui32"), 4, false},
    {letters("ui64"), 8, false}, {letters("si8 "), 1, true},  {letters("si16"), 2, true},
    {letters("si32"), 4, true},  {letters("si64"), 8, true},  {letters("flag"), 1, false},
};

// One whose size is the key's own.
constexpr uint32_t kHex = letters("hex_");

constexpr uint32_t kFloat = letters("flt ");

// Minutes that are not known.
constexpr int64_t kNoTime = 0xffff;

uint64_t littleEndian(const std::vector<uint8_t> &bytes) {
  uint64_t value = 0;
  for (size_t at = 0; at < bytes.size(); ++at) {
    value |= uint64_t{bytes[at]} << (8 * at);
  }
  return value;
}

uint32_t amount(const std::optional<int64_t> &value) {
  return static_cast<uint32_t>(std::clamp<int64_t>(value.value_or(0), 0, UINT32_MAX));
}

uint32_t seconds(const std::optional<int64_t> &minutes) {
  return (minutes.value_or(kNoTime) == kNoTime) ? 0 : amount(*minutes * 60);
}

// The charge left comes through from the battery's own gauge, most significant byte first, under
// some versions of the SMC's firmware and not under others. The one that agrees with the percentage
// is right.
uint32_t remainingOf(int64_t value, uint32_t full, int64_t percent) {
  auto one = static_cast<uint16_t>(value);
  auto other = std::byteswap(one);
  auto expected = static_cast<int64_t>(full) * percent / 100;
  return (std::abs(one - expected) <= std::abs(other - expected)) ? one : other;
}
} // namespace

std::optional<uint32_t> letters(const std::string &name) {
  if (name.size() != 4) {
    return std::nullopt;
  }
  uint32_t value = 0;
  for (auto letter : name) {
    value = (value << 8) | static_cast<uint8_t>(letter);
  }
  return value;
}

std::optional<int64_t> whole(const Value &value) {
  if (value.type == kHex) {
    return (value.bytes.empty() || (value.bytes.size() > sizeof(int64_t)))
               ? std::nullopt
               : std::optional(static_cast<int64_t>(littleEndian(value.bytes)));
  }
  for (const auto &each : kWhole) {
    if ((each.type != value.type) || (each.size != value.bytes.size())) {
      continue;
    }
    auto shift = 64 - 8 * each.size;
    auto high = littleEndian(value.bytes) << shift;
    return each.isSigned ? static_cast<int64_t>(high) >> shift
                         : static_cast<int64_t>(high >> shift);
  }
  return std::nullopt;
}

std::optional<int64_t> thousandths(const Value &value) {
  if (value.type != kFloat) {
    auto number = whole(value);
    return number ? std::optional(*number * 1000) : std::nullopt;
  }
  if (value.bytes.size() != sizeof(float)) {
    return std::nullopt;
  }
  auto number = std::bit_cast<float>(static_cast<uint32_t>(littleEndian(value.bytes)));
  if (!std::isfinite(number) || (std::abs(number) > 1e12f)) {
    return std::nullopt;
  }
  return std::llround(static_cast<double>(number) * 1000);
}

std::optional<Battery> batteryFrom(const BatteryKeys &keys) {
  if (!keys.design || (*keys.design <= 0)) {
    return std::nullopt;
  }

  Battery battery;
  battery.lastFull = amount(keys.full);
  battery.designCapacity = amount(keys.design);
  battery.voltage = amount(keys.millivolts);
  battery.cycles = amount(keys.cycles);
  battery.critical = keys.almostEmpty.value_or(0) != 0;
  if (keys.percent) {
    battery.percent = static_cast<uint8_t>(std::clamp<int64_t>(*keys.percent, 0, 100));
    battery.remaining = remainingOf(keys.remaining.value_or(0), battery.lastFull, battery.percent);
  }

  auto current = keys.milliamps.value_or(0);
  battery.charging = current > 0;
  battery.discharging = current < 0;
  battery.rate = amount(std::abs(current));
  battery.seconds = battery.charging      ? seconds(keys.untilFull)
                    : battery.discharging ? seconds(keys.untilEmpty)
                                          : 0;
  return battery;
}

Notice noticeIn(uint64_t message) {
  // What it is about, then which of a kind and how that is now. A button is pressed and let go, and
  // is said to be held, which only the first of the two is acted on for.
  constexpr uint8_t kPressed = 1;
  constexpr uint8_t kButton = 0x01;
  constexpr uint8_t kButtonWithReader = 0x06;
  auto about = static_cast<uint16_t>(message >> 48);
  auto which = static_cast<uint8_t>(message >> 40);
  auto now = static_cast<uint8_t>(message >> 32);
  switch (about) {
  case 0x7201:
    return ((which == kButton) || (which == kButtonWithReader)) && (now == kPressed)
               ? Notice::kPowerButton
               : Notice::kOther;
  case 0x7203:
    return Notice::kLid;
  case 0x7101: // what the charger does
  case 0x7102: // the battery is almost empty
  case 0x7106: // what a port gives
  case 0x7113: // a plug
    return Notice::kPower;
  default:
    return Notice::kOther;
  }
}

uint64_t timeFrom(uint64_t clock, uint64_t offset) {
  constexpr uint64_t kSecond = 1'000'000'000;
  constexpr unsigned kFractionBits = 15;
  constexpr uint64_t kFraction = (1u << kFractionBits) - 1;
  auto ticks = (clock + offset) & ((uint64_t{1} << 48) - 1);
  return (ticks >> kFractionBits) * kSecond + (((ticks & kFraction) * kSecond) >> kFractionBits);
}
} // namespace desktop::apple_smc

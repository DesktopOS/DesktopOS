/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What the keys of a Mac's SMC say
 *   Desktop Drivers
 **********************************************************/
#include "keys.h"

#include <cstdio>

namespace desktop::apple_smc {
namespace {
int failures = 0;

void check(const char *what, bool passed) {
  if (!passed) {
    std::printf("FAILED: %s\n", what);
    ++failures;
  }
}

void numbers() {
  check("a byte", whole({letters("ui8 "), {200}}) == 200);
  check("two, the least first", whole({letters("ui16"), {0x34, 0x12}}) == 0x1234);
  check("one less than zero", whole({letters("si16"), {0x18, 0xfc}}) == -1000);
  check("one that fills its type", whole({letters("si64"), std::vector<uint8_t>(8, 0xff)}) == -1);
  check("one of a size of its own", whole({letters("hex_"), {1, 2, 3}}) == 0x030201);
  check("a type of another size", !whole({letters("ui16"), {1, 2, 3, 4}}));
  check("letters are no number", !whole({letters("ch8*"), {'a'}}));
  check("nor is nothing", !whole({letters("hex_"), {}}));

  check("a fraction", thousandths({letters("flt "), {0, 0, 0x0b, 0x42}}) == 34750);
  check("one less than zero", thousandths({letters("flt "), {0, 0, 0x20, 0xc0}}) == -2500);
  check("a whole number", thousandths({letters("ui8 "), {3}}) == 3000);
  check("one that is not finite", !thousandths({letters("flt "), {0, 0, 0x80, 0x7f}}));
  check("one that is cut short", !thousandths({letters("flt "), {0, 0}}));
}

void batteries() {
  check("no battery", !batteryFrom({}));

  BatteryKeys keys;
  keys.percent = 62;
  keys.remaining = 5146;
  keys.full = 8300;
  keys.design = 8694;
  keys.millivolts = 12100;
  keys.milliamps = -950;
  keys.cycles = 123;
  keys.untilEmpty = 325;
  keys.untilFull = 0xffff;
  auto battery = batteryFrom(keys);
  check("one in use", battery && battery->discharging && !battery->charging && !battery->critical);
  check("its charge", battery && (battery->percent == 62) && (battery->remaining == 5146) &&
                          (battery->lastFull == 8300) && (battery->designCapacity == 8694));
  check("what it gives and for how long",
        battery && (battery->rate == 950) && (battery->seconds == 325 * 60) &&
            (battery->voltage == 12100) && (battery->cycles == 123));

  keys.remaining = 0x1a14; // 5146, the other way around
  check("a charge the other way around", batteryFrom(keys)->remaining == 5146);

  keys.milliamps = 2000;
  battery = batteryFrom(keys);
  check("one that is charging, for an unknown time",
        battery->charging && !battery->discharging && !battery->seconds);
  keys.milliamps = 0;
  keys.almostEmpty = 1;
  battery = batteryFrom(keys);
  check("one that does neither", !battery->charging && !battery->discharging && !battery->rate);
  check("one that is almost empty", battery->critical);
  keys.percent.reset();
  check("one that does not say how full it is", batteryFrom(keys)->percent == 255);
}

void notices() {
  check("the power button", noticeIn(0x7201'0101'0000'0018) == Notice::kPowerButton);
  check("the same with a finger on its reader",
        noticeIn(0x7201'0601'0000'0018) == Notice::kPowerButton);
  check("letting go of it", noticeIn(0x7201'0100'0000'0018) == Notice::kOther);
  check("holding it", noticeIn(0x7201'fe01'0000'0018) == Notice::kOther);
  check("the lid", noticeIn(0x7203'0100'0000'0018) == Notice::kLid);
  check("a charger", noticeIn(0x7113'0100'0000'0018) == Notice::kPower);
  check("something else", noticeIn(0x7001'0000'0000'0018) == Notice::kOther);
}

void clocks() {
  constexpr uint64_t kSecond = 1'000'000'000;
  constexpr uint64_t kNow = 1'798'761'600; // 2027-01-01
  check("the time", timeFrom(100 << 15, (kNow - 100) << 15) == kNow * kSecond);
  check("half a second more",
        timeFrom((100 << 15) + 0x4000, (kNow - 100) << 15) == kNow * kSecond + kSecond / 2);
  check("a clock ahead of the time",
        timeFrom((kNow + 5) << 15, ((uint64_t{1} << 48) - (5 << 15))) == kNow * kSecond);
}
} // namespace
} // namespace desktop::apple_smc

int main() {
  desktop::apple_smc::numbers();
  desktop::apple_smc::batteries();
  desktop::apple_smc::notices();
  desktop::apple_smc::clocks();
  if (!desktop::apple_smc::failures) {
    std::printf("The SMC's keys passed.\n");
  }
  return desktop::apple_smc::failures ? 1 : 0;
}

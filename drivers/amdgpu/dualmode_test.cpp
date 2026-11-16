/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   DisplayPort dual-mode adaptor tests
 *   Desktop Drivers
 **********************************************************/
#include "dualmode.h"

#include <cstdio>

using namespace desktop::amdgpu;

namespace {
int failures = 0;

void check(const char *what, bool held) {
  if (!held) {
    printf("%s\n", what);
    ++failures;
  }
}

// What the laptop's HDMI port answered at I2C address 0x40 under Linux (drivers/amdgpu/README.md,
// The HDMI port).
constexpr uint8_t kPs8209[DualModeAdaptor::kSize] = {
    0x44, 0x50, 0x2d, 0x48, 0x44, 0x4d, 0x49, 0x20, 0x41, 0x44, 0x41, 0x50, 0x54, 0x4f, 0x52, 0x04,
    0xa0, 0x00, 0x1c, 0xf8, 0x50, 0x53, 0x38, 0x32, 0x30, 0x39, 0xa2, 0x00, 0x00, 0xf0, 0x0f, 0x00,
};
} // namespace

int main() {
  auto found = DualModeAdaptor::parse(kPs8209);
  check("the laptop's adaptor is found", found.has_value());
  if (found) {
    check("it is type 2", found->type == 2);
    check("it passes HDMI", found->hdmi);
    check("it is Parade's", found->oui == 0x001cf8);
    check("it is a PS8209", found->device == "PS8209");
    check("it passes 600 MHz, as Linux read it", found->maxTmdsKhz == 600'000);
    check("it says so",
          found->describe() == "Parade PS8209, a type 2 HDMI adaptor passing up to 600 MHz");
  }

  // A type 1 adaptor gives the string alone, and passes 165 MHz.
  uint8_t type1[DualModeAdaptor::kSize] = {};
  for (size_t index = 0; index < 16; ++index) {
    type1[index] = kPs8209[index];
  }
  auto older = DualModeAdaptor::parse(type1);
  check("a type 1 adaptor is found", older && (older->type == 1) && older->hdmi &&
                                         (older->maxTmdsKhz == 165'000) && older->device.empty());

  // A type 2 adaptor that gives no limit passes 165 MHz.
  uint8_t unlimited[DualModeAdaptor::kSize];
  for (size_t index = 0; index < DualModeAdaptor::kSize; ++index) {
    unlimited[index] = kPs8209[index];
  }
  unlimited[0x1d] = 0xff;
  auto silent = DualModeAdaptor::parse(unlimited);
  check("a type 2 adaptor without a limit passes 165 MHz",
        silent && (silent->maxTmdsKhz == 165'000));

  // Nothing there reads as all ones, as no adaptor.
  uint8_t nothing[DualModeAdaptor::kSize];
  for (auto &byte : nothing) {
    byte = 0xff;
  }
  check("no adaptor is none", !DualModeAdaptor::parse(nothing));
  check("too few bytes are none", !DualModeAdaptor::parse(std::span(kPs8209).first(16)));

  if (failures) {
    printf("%d dual-mode adaptor check%s failed.\n", failures, failures == 1 ? "" : "s");
    return 1;
  }
  return 0;
}

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The registers of a Mac's USB-C port controller, test
 *   Desktop Drivers
 **********************************************************/
#include "chip.h"

#include <cstdio>

namespace desktop::apple_typec {
namespace {
int failures = 0;

void check(const char *what, bool passed) {
  if (!passed) {
    std::printf("FAILED: %s\n", what);
    ++failures;
  }
}

void transfers() {
  auto mask = encodeWrite(Register::kInterruptMask, 0x502);
  check("a write is the register, its length and its bytes",
        mask == std::vector<uint8_t>{0x16, 8, 0x02, 0x05, 0, 0, 0, 0, 0, 0});
  check("the events can be cleared", encodeWrite(Register::kInterruptClear, 2).has_value());
  auto refused = true;
  for (unsigned at = 0; at < 0x100; ++at) {
    if ((at != 0x16) && (at != 0x18)) {
      refused = refused && !encodeWrite(static_cast<Register>(at), 0);
    }
  }
  check("no other register is written", refused);

  const uint8_t longer[] = {0x31, 0x01, 0x02, 0x03, 0x84};
  check("a read of the start of a longer register", decodeRead(longer) == 0x84030201);
  const uint8_t shorter[] = {2, 1, 2, 3, 4};
  check("one of a shorter register", !decodeRead(shorter));
  check("one of nothing", !decodeRead({}));
}

void states() {
  check("nothing in the port", stateOf(0x00, 0x31) == State{});
  check("a charger", stateOf(0x01, 0x00) == State{.plugged = true});
  check("a disk",
        stateOf(0x01, 0x31) == State{.plugged = true, .usb2 = true, .usb3 = true, .host = true});
  check("a keyboard, the plug the other way up",
        stateOf(0x11, 0x11) == State{.plugged = true, .flipped = true, .usb2 = true, .host = true});
  check("another computer",
        stateOf(0x01, 0xb1) == State{.plugged = true, .usb2 = true, .usb3 = true});
  check("a display with USB",
        stateOf(0x01, 0x111) ==
            State{.plugged = true, .usb2 = true, .displayPort = true, .host = true});
  check("a Thunderbolt dock",
        stateOf(0x01, 0x10001) == State{.plugged = true, .thunderbolt = true});
}
} // namespace
} // namespace desktop::apple_typec

int main() {
  desktop::apple_typec::transfers();
  desktop::apple_typec::states();
  if (!desktop::apple_typec::failures) {
    std::printf("All checks passed.\n");
  }
  return desktop::apple_typec::failures ? 1 : 0;
}

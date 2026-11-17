/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Display scale tests
 *   Desktop Compositor
 **********************************************************/
#include "display-scale.h"

#include <cstdio>

using namespace desktop::compositor;

namespace {
int failures = 0;

void check(const char *what, bool held) {
  if (!held) {
    printf("%s\n", what);
    ++failures;
  }
}
} // namespace

int main() {
  // The Dell U2515H on the laptop's HDMI port: 25 inches of 2560x1440, 118 per inch.
  check("the laptop's monitor is drawn at 100%", scaleFromSize(2560, 1440, 553, 311) == 120);
  // The proposal's examples.
  check("a 27-inch 2560x1440 monitor is drawn at 100%", scaleFromSize(2560, 1440, 597, 336) == 120);
  check("a 27-inch 3840x2160 monitor is drawn at 150%", scaleFromSize(3840, 2160, 597, 336) == 180);
  // A 13-inch 2560x1600 panel (227 per inch) at 200%, and QEMU's displays, which say 100 per inch.
  check("a 13-inch 2560x1600 panel is drawn at 200%", scaleFromSize(2560, 1600, 286, 179) == 240);
  check("QEMU's 2560x1920 display is drawn at 100%", scaleFromSize(2560, 1920, 650, 488) == 120);
  check("a coarse display is never drawn below 100%", scaleFromSize(1024, 768, 400, 300) == 120);
  check("a display without a size gives none", !scaleFromSize(1920, 1080, 0, 0));

  constexpr uint32_t kSystem = 150;
  check("a display takes its own setting",
        displayScale({.chosen = 240, .fromSize = 120}, kSystem) == 240);
  check("a display without a setting takes its size's",
        displayScale({.fromSize = 180}, kSystem) == 180);
  check("and without a size the fallback", displayScale({}, kSystem) == kSystem);

  // The Dell's modes, preferred first, and a person's choice among them.
  const DisplayMode dell[] = {{2560, 1440, 59950}, {1920, 1080, 60000}, {1920, 1080, 50000}};
  check("a display with no choice is lit at its preferred mode", modeFor(dell, std::nullopt) == 0);
  check("a chosen size and refresh rate is lit at that mode",
        modeFor(dell, ChosenMode{1920, 1080, 50000}) == 2);
  check("a chosen refresh rate takes the nearest offered",
        modeFor(dell, ChosenMode{1920, 1080, 59940}) == 1);
  check("a chosen size alone takes its first mode", modeFor(dell, ChosenMode{1920, 1080, {}}) == 1);
  check("a size the display does not offer leaves the preferred mode",
        modeFor(dell, ChosenMode{1280, 1024, 60000}) == 0);
  check("a display with no modes has none", !modeFor({}, ChosenMode{1920, 1080, {}}));

  if (failures) {
    printf("%d failed\n", failures);
    return 1;
  }
  printf("Display scales: all passed\n");
  return 0;
}

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Display scale tests
 *   Desktop Compositor
 **********************************************************/
#include "display-scale.h"

#include <cmath>
#include <cstdio>
#include <vector>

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
  // Monitors aim for 109 units per inch. The Dell U2515H on the laptop's HDMI port: 25 inches of
  // 2560x1440, 118 per inch.
  check("the laptop's monitor is drawn at 100%", scaleFromSize(2560, 1440, 553, 311, false) == 120);
  check("a 27-inch 2560x1440 monitor is drawn at 100%",
        scaleFromSize(2560, 1440, 597, 336, false) == 120);
  check("a 27-inch 3840x2160 monitor is drawn at 150%",
        scaleFromSize(3840, 2160, 597, 336, false) == 180);
  check("a coarse display is never drawn below 100%",
        scaleFromSize(1024, 768, 400, 300, false) == 120);
  check("a display without a size gives none", !scaleFromSize(1920, 1080, 0, 0, false));

  // Built-in panels aim for 127. The XPS 13's, 288x180 mm of 2560x1600 (226 per inch), is 135 at
  // 166 2/3% and 113 at 200%; 175% is not offered it.
  check("the XPS 13's panel is drawn at 166 2/3%",
        scaleFromSize(2560, 1600, 288, 180, true) == 200);
  check("the same density as a monitor is drawn at 200%",
        scaleFromSize(2560, 1600, 288, 180, false) == 240);
  check("a 16-inch 3456x2234 panel (254 per inch), which divides only at 100% and 200%, is drawn "
        "at 200%",
        scaleFromSize(3456, 2234, 345, 223, true) == 240);

  // A display of unknown size is drawn at the system scale where that leaves it 1280x800 units.
  check("2560x1600 pixels of unknown size are drawn at 200%",
        scaleFromPixels(2560, 1600, 240) == 240);
  check("so are 2560x1920", scaleFromPixels(2560, 1920, 240) == 240);
  check("and 1600x2560, on its side", scaleFromPixels(1600, 2560, 240) == 240);
  check("2560x1440 leaves too few lines, and is drawn at 100%",
        scaleFromPixels(2560, 1440, 240) == 120);
  check("1920x1080 is drawn at 100%", scaleFromPixels(1920, 1080, 240) == 120);
  check("1280x800 is drawn at 100%", scaleFromPixels(1280, 800, 240) == 120);
  check("a system scale of 150% fits 1920x1200", scaleFromPixels(1920, 1200, 180) == 180);
  check("a system scale below 100% is always taken", scaleFromPixels(1024, 768, 60) == 60);
  check("a display with no pixels yet takes the system scale", scaleFromPixels(0, 0, 240) == 240);

  // The scales offered divide the display into whole units and meet whole pixels at least every
  // five units.
  using Scales = std::vector<uint32_t>;
  check("1920x1080 is offered 100% to 400% in the steps that divide it",
        offeredScales(1920, 1080) ==
            Scales{120, 144, 150, 160, 180, 192, 200, 240, 288, 300, 320, 360, 400, 450, 480});
  check("2560x1600 is offered 160% and 166 2/3% but not 150% or 175%",
        offeredScales(2560, 1600) == Scales{120, 150, 160, 192, 200, 240, 300, 320, 384, 400, 480});
  check("3456x2234 divides only at 100% and 200%", offeredScales(3456, 2234) == Scales{120, 240});
  check("but with a camera in its first rows at any that divides its width",
        offeredScales(3456, 2234, true) == offeredScales(3456, 2160) &&
            offeredScales(3456, 2160).size() > 2);
  check("1366x768 too", offeredScales(1366, 768) == Scales{120, 240});
  check("a display with no size is offered nothing", offeredScales(0, 0).empty());
  check("a display's density comes from its diagonal",
        std::lround(*pixelsPerInch(3840, 2160, 597, 336)) == 163);

  check("a display takes its own setting",
        displayScale({.chosen = 240, .fromSize = 120, .fromPixels = 150}) == 240);
  check("a display without a setting takes its size's",
        displayScale({.fromSize = 180, .fromPixels = 150}) == 180);
  check("and without a size its pixels'", displayScale({.fromPixels = 150}) == 150);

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

  // A television that takes HDR at 1080p but not at 4K, as over a link too slow for it.
  const DisplayMode television[] = {{.width = 3840, .height = 2160, .refreshMillihertz = 60000},
                                    {.width = 1920,
                                     .height = 1080,
                                     .refreshMillihertz = 60000,
                                     .minimumRefreshMillihertz = 40000,
                                     .hdr = true}};
  ChosenMode smaller{1920, 1080, 60000};
  check("a mode is lit in HDR where it offers it and it is asked for",
        lightingFor(television, smaller, true, true) == television[1]);
  const DisplayMode ordinary{
      .width = 1920, .height = 1080, .refreshMillihertz = 60000, .minimumRefreshMillihertz = 40000};
  check("and without where it is not, as it is otherwise",
        lightingFor(television, smaller, true, false) == ordinary);
  const DisplayMode fixed{.width = 1920, .height = 1080, .refreshMillihertz = 60000};
  check("one that offers variable refresh is lit without where it is turned off",
        lightingFor(television, smaller, false, false) == fixed);
  check("and still offers it and HDR", offeredAt(television, fixed) == television[1]);
  check("a mode the display does not have offers nothing",
        !offeredAt(television, {.width = 1280, .height = 720, .refreshMillihertz = 60000}));
  check("asking for HDR does not choose another mode",
        lightingFor(television, std::nullopt, true, true) == television[0]);
  check("a display with no modes is lit at none", !lightingFor({}, smaller, true, true));

  if (failures) {
    printf("%d failed\n", failures);
    return 1;
  }
  printf("Display scales: all passed\n");
  return 0;
}

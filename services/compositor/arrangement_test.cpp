/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Display arrangement tests
 *   Desktop Compositor
 **********************************************************/
#include "arrangement.h"

#include <cstdio>

using namespace desktop::compositor::arrangement;

namespace {
int failures = 0;

void check(const char *what, bool held) {
  if (!held) {
    printf("%s\n", what);
    ++failures;
  }
}

bool at(const std::vector<Spot> &spots, std::initializer_list<Spot> expected) {
  return std::ranges::equal(spots, expected);
}
} // namespace

int main() {
  // The laptop's panel at 125% and the Dell at 100%, in pixels at the system scale.
  constexpr uint32_t kPanelWidth = 1920, kPanelHeight = 1080;
  constexpr uint32_t kMonitorWidth = 3200, kMonitorHeight = 1800;
  Display panel{kPanelWidth, kPanelHeight, {}};
  Display monitor{kMonitorWidth, kMonitorHeight, {}};

  {
    std::vector<Display> displays{panel};
    check("one display is at the origin", at(arrange(displays), {{0, 0}}));
    displays[0].wanted = Spot{500, 300};
    check("one display wanted elsewhere is at the origin all the same",
          at(arrange(displays), {{0, 0}}));
  }
  {
    std::vector<Display> displays{panel, monitor};
    check("a display wanted nowhere goes to the right, its top level",
          at(arrange(displays), {{0, 0}, {kPanelWidth, 0}}));
  }
  {
    // Wanted to the left of the panel, so everything moves right to keep the least x zero.
    auto monitor = Display{kMonitorWidth, kMonitorHeight, Spot{-3200, 0}};
    std::vector<Display> displays{panel, monitor};
    check("a display wanted to the left puts the others to its right",
          at(arrange(displays), {{kMonitorWidth, 0}, {0, 0}}));
  }
  {
    // Above, centered: the panel's middle under the monitor's.
    auto monitor = Display{kMonitorWidth, kMonitorHeight, Spot{-640, -1800}};
    std::vector<Display> displays{panel, monitor};
    check("a display wanted above stays there", at(arrange(displays), {{640, 1800}, {0, 0}}));
  }
  {
    // Its top is 580 above the panel's bottom, and its left 920 short of the panel's right.
    auto monitor = Display{kMonitorWidth, kMonitorHeight, Spot{1000, 500}};
    std::vector<Display> displays{panel, monitor};
    check("a display wanted over another moves to the nearest edge",
          at(arrange(displays), {{0, 0}, {1000, kPanelHeight}}));
  }
  {
    auto monitor = Display{kMonitorWidth, kMonitorHeight, Spot{5000, 200}};
    std::vector<Display> displays{panel, monitor};
    check("a display wanted apart from the others is brought to touch one",
          at(arrange(displays), {{0, 0}, {kPanelWidth, 200}}));
  }
  {
    // Past the panel's corner: it slides up its right edge to share kMinimumShared of it.
    auto monitor = Display{kMonitorWidth, kMonitorHeight, Spot{1950, 1080}};
    std::vector<Display> displays{panel, monitor};
    check("a display touching only at a corner is slid to share some of an edge",
          at(arrange(displays), {{0, 0}, {kPanelWidth, kPanelHeight - kMinimumShared}}));
  }
  {
    std::vector<Display> displays{panel, monitor};
    displays[1].wanted = Spot{kPanelWidth, 10};
    check("a display a little off level is not lined up without snapping",
          at(arrange(displays), {{0, 0}, {kPanelWidth, 10}}));
    check("and with it, its top is level with the other's",
          at(arrange(displays, 16), {{0, 0}, {kPanelWidth, 0}}));
    displays[1].wanted = Spot{kPanelWidth, -1800 + 1080 + 12};
    check("its bottom lines up with the other's",
          at(arrange(displays, 16), {{0, 1800 - 1080}, {kPanelWidth, 0}}));
  }
  {
    // Three: the third goes to the right of both, and one wanted where two others are is put
    // beside one of them.
    Display third{1280, 1024, {}};
    std::vector<Display> displays{panel, monitor, third};
    check("a third display goes to the right of the others",
          at(arrange(displays), {{0, 0}, {kPanelWidth, 0}, {kPanelWidth + kMonitorWidth, 0}}));
    // Above the monitor is nearest, which moves the other two down.
    displays[2].wanted = Spot{kPanelWidth + 100, 100};
    check("a display wanted over another lands where it overlaps neither",
          at(arrange(displays), {{0, 1024}, {kPanelWidth, 1024}, {kPanelWidth + 100, 0}}));
  }
  {
    // Positions a record keeps, all of them valid, are kept as they are.
    std::vector<Display> displays{{kPanelWidth, kPanelHeight, Spot{3200, 360}},
                                  {kMonitorWidth, kMonitorHeight, Spot{0, 0}}};
    check("a valid arrangement is kept", at(arrange(displays), {{3200, 360}, {0, 0}}));
  }

  if (failures) {
    printf("%d failed\n", failures);
    return 1;
  }
  printf("Display arrangement: all passed\n");
  return 0;
}

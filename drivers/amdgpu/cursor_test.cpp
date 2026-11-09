/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU hardware cursor tests
 *   Desktop Drivers
 **********************************************************/
#include "cursor.h"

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

constexpr uint32_t kWidth = 1920;
constexpr uint32_t kHeight = 1080;
constexpr uint32_t kPixelClock = 138'650;
} // namespace

int main() {
  // What the laptop's register trace wrote for a cursor image at (955, 538).
  auto placed = placeCursor(955, 538, 256, 256, kWidth, kHeight, kPixelClock);
  check("the position matches the trace", placed.position == 0x03bb021a);
  check("the hot spot matches the trace", placed.hotspot == 0);
  check("the destination matches the trace", placed.destination == 0x14a);
  check("it is visible", placed.visible);

  auto corner = placeCursor(-3, -7, 32, 32, kWidth, kHeight, kPixelClock);
  check("an image past the top left is placed at the corner", corner.position == 0);
  check("and the hot spot cuts off what is past it", corner.hotspot == ((3u << 16) | 7));
  check("with no destination offset", corner.destination == 0);
  check("still visible", corner.visible);

  check("wholly left of the screen",
        !placeCursor(-32, 0, 32, 32, kWidth, kHeight, kPixelClock).visible);
  check("wholly above it", !placeCursor(0, -32, 32, 32, kWidth, kHeight, kPixelClock).visible);
  check("past the right edge",
        !placeCursor(kWidth, 0, 32, 32, kWidth, kHeight, kPixelClock).visible);
  check("past the bottom edge",
        !placeCursor(0, kHeight, 32, 32, kWidth, kHeight, kPixelClock).visible);
  check("the last pixel of a row is on screen",
        placeCursor(kWidth - 1, 0, 32, 32, kWidth, kHeight, kPixelClock).visible);
  check("the last pixel of an image is on screen",
        placeCursor(-31, 0, 32, 32, kWidth, kHeight, kPixelClock).visible);

  check("an unknown pixel clock leaves the destination at the start",
        placeCursor(955, 0, 32, 32, kWidth, kHeight, 0).destination == 0);

  check("the size register holds both sides", kCursorSize == 0x01000100);

  if (failures) {
    printf("%d hardware cursor checks failed\n", failures);
    return 1;
  }
  printf("hardware cursor checks passed\n");
  return 0;
}

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU DisplayPort stream choice tests
 *   Desktop Drivers
 **********************************************************/
#include "stream.h"

#include <cstdio>

using namespace desktop;
using namespace desktop::amdgpu;

namespace {
int failures = 0;

void check(const char *what, bool held) {
  if (!held) {
    printf("%s\n", what);
    ++failures;
  }
}

display::Timing mode(uint32_t pixelClockKhz) {
  display::Timing timing;
  timing.pixelClockKhz = pixelClockKhz;
  return timing;
}
} // namespace

int main() {
  auto rgb = streamFor({dp::kHbr2, 2}, mode(262'750), true);
  check("3840x2160 at 30 Hz goes in RGB over two lanes at HBR2",
        rgb && (rgb->format == PixelFormat{Encoding::kRgb, 8}) &&
            (rgb->link == dp::Link{dp::kHbr2, 2}));
  auto subsampled = streamFor({dp::kHbr2, 2}, mode(533'250), true);
  check("3840x2160 at 60 Hz falls back to YCbCr 4:2:2 there, as amdgpu sent it",
        subsampled && (subsampled->format == PixelFormat{Encoding::kYcbcr422, 8}) &&
            (subsampled->link == dp::Link{dp::kHbr2, 2}));
  check("but not for a display that does not take 4:2:2",
        !streamFor({dp::kHbr2, 2}, mode(533'250), false));
  // HDR's ten bits a component where they fit, then RGB at eight, then YCbCr 4:2:2.
  auto deep = [](const dp::Link &verified, uint32_t pixelClockKhz) {
    auto stream = streamFor(verified, mode(pixelClockKhz), true, true);
    return stream ? stream->format : PixelFormat{Encoding::kRgb, 0};
  };
  check("four lanes at HBR2 carry 3840x2160 at 60 Hz in RGB at 10 bits",
        deep({dp::kHbr2, 4}, 533'250) == PixelFormat{Encoding::kRgb, 10});
  check("four lanes at HBR3 carry 3840x2160 at 95 Hz in RGB at 8 bits, not 10",
        deep({dp::kHbr3, 4}, 900'000) == PixelFormat{Encoding::kRgb, 8});
  check("four lanes at HBR3 carry 3840x2160 at 120 Hz in 4:2:2 at 10 bits",
        deep({dp::kHbr3, 4}, 1'188'000) == PixelFormat{Encoding::kYcbcr422, 10});
  check("two lanes at HBR2 carry 3840x2160 at 60 Hz in 4:2:2 at 8 bits",
        deep({dp::kHbr2, 2}, 533'250) == PixelFormat{Encoding::kYcbcr422, 8});

  if (failures) {
    printf("%d DisplayPort stream check(s) failed.\n", failures);
    return 1;
  }
  return 0;
}

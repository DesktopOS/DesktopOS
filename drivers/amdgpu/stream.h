/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU DisplayPort stream choice
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "../displayport/dpcd.h"
#include "pixelformat.h"

#include <display/edid.h>
#include <optional>

namespace desktop::amdgpu {

// What a mode is sent with: the slowest link that carries it, and its pixels' format.
struct Stream {
  dp::Link link;
  PixelFormat format;
};

// amdgpu_dm's create_validate_stream_for_sink for a DisplayPort display, as far as this driver
// follows it: RGB over the slowest link within `verified` that carries it, or where none does and
// the display takes YCbCr 4:2:2 (`ycbcr422`), that over the slowest that carries it. With `deep`,
// each at 10 bits a component where a link carries that, and otherwise at 8: RGB at 8 bits comes
// before 4:2:2 at 10, since text loses more to the second than a dithered gradient to the first.
// None if nothing fits.
inline std::optional<Stream> streamFor(const dp::Link &verified, const display::Timing &timing,
                                       bool ycbcr422, bool deep = false) {
  for (auto encoding : {Encoding::kRgb, Encoding::kYcbcr422}) {
    if ((encoding == Encoding::kYcbcr422) && !ycbcr422) {
      break;
    }
    for (auto bits : {10u, 8u}) {
      PixelFormat format{encoding, bits};
      if ((bits == 10) && !deep) {
        continue;
      }
      if (auto link = dp::leastCarrying(verified, timing, format.bitsPerPixel())) {
        return Stream{*link, format};
      }
    }
  }
  return std::nullopt;
}
} // namespace desktop::amdgpu

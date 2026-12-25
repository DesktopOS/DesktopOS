/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   How a display stream sends its pixels
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <display/color.h>
#include <optional>

namespace desktop::amdgpu {

// RGB in the full range, or YCbCr 4:2:2 in the limited one, BT.709's or in HDR BT.2020's, as amdgpu
// sends a mode a DisplayPort link does not carry in RGB where the display takes it.
enum class Encoding { kRgb, kYcbcr422 };

// An encoding, at 8 or 10 bits a component.
struct PixelFormat {
  Encoding encoding = Encoding::kRgb;
  unsigned bits = 8;

  bool operator==(const PixelFormat &) const = default;

  // YCbCr 4:2:2 has two components a pixel, one of them brightness.
  unsigned bitsPerPixel() const { return bits * (encoding == Encoding::kYcbcr422 ? 2 : 3); }

  // As "RGB at 10 bits".
  const char *describe() const {
    return encoding == Encoding::kYcbcr422
               ? (bits == 10 ? "YCbCr 4:2:2 at 10 bits" : "YCbCr 4:2:2 at 8 bits")
               : (bits == 10 ? "RGB at 10 bits" : "RGB at 8 bits");
  }
};

// What a stream carries: its pixels' format, and in HDR, each a PQ luminance in BT.2020, what the
// display is told of the picture. `rangeSelectable` is whether an HDMI display takes the RGB range
// its AVI InfoFrame names, from its EDID.
struct Signal {
  PixelFormat format;
  std::optional<display::color::HdrDisplay> hdr;
  bool rangeSelectable = false;
};
} // namespace desktop::amdgpu

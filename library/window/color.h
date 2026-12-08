/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The colors the compositor describes
 *   Desktop Libraries
 **********************************************************/
#pragma once
#include <display/color.h>
#include <window.capnp.h>

namespace desktop::window {

// The primaries of a color the compositor describes, by name or chromaticities, as configure's and
// screenshot's are, whose curve is sRGB's.
inline display::color::Primaries primariesOf(::ColorDescription::Reader color) {
  if (!color.isDescribed()) {
    return display::color::kSrgb;
  }
  auto primaries = color.getDescribed().getPrimaries();
  if (primaries.isCustom()) {
    auto custom = primaries.getCustom();
    auto point = [](::Chromaticity::Reader at) {
      return display::color::Point{at.getX(), at.getY()};
    };
    return {point(custom.getRed()), point(custom.getGreen()), point(custom.getBlue()),
            point(custom.getWhite())};
  }
  switch (primaries.getNamed()) {
  case ::ColorPrimaries::DISPLAY_P3:
    return display::color::kDisplayP3;
  case ::ColorPrimaries::ADOBE_RGB:
    return display::color::kAdobeRgb;
  case ::ColorPrimaries::BT2020:
    return display::color::kBt2020;
  default:
    return display::color::kSrgb;
  }
}
} // namespace desktop::window

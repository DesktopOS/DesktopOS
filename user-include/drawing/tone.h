/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Tone mapping
 *   Desktop Drawing Library
 **********************************************************/
#pragma once
#include "include/core/SkColorFilter.h"
#include "include/core/SkColorSpace.h"
#include "include/core/SkRefCnt.h"
#include <algorithm>
#include <cmath>
#include <desktop/export.h>

namespace desktop::drawing {

// The luminance, in cd/m², that HDR content gives its diffuse white where it does not say, as
// ITU-R BT.2408 has it; and the brightest it holds where it does not say, which most is mastered
// to.
inline constexpr float kReferenceWhite = 203;
inline constexpr float kUsualPeak = 1000;

// The curve of a color space whose pixels are PQ's, SMPTE ST 2084's, or HLG's, ITU-R BT.2100's
// hybrid log-gamma as graded for a display reaching `peak`. In its linear light one is `white`, and
// brighter pixels are more.
inline skcms_TransferFunction pqCurve(float white = kReferenceWhite) {
  auto curve = SkNamedTransferFn::kPQ;
  curve.a = white;
  return curve;
}
inline skcms_TransferFunction hlgCurve(float peak = kUsualPeak, float white = kReferenceWhite) {
  auto curve = SkNamedTransferFn::kHLG;
  curve.a = white;
  curve.b = peak;
  // The system gamma BT.2100 gives a display of 400 to 2000 cd/m².
  curve.c = 1.2f + 0.42f * std::log10(std::clamp(peak, 400.0f, 2000.0f) / 1000);
  return curve;
}

// What a paint drawing an HDR picture filters its colors with to show it on a display of less
// range: the picture, in a color space of PQ's or HLG's curve, reaches `peak` times its reference
// white, and the display `headroom` times it, one for a display of ordinary range. The curve is
// ITU-R BT.2390's: dark and middle tones keep their light, and lighter ones are rolled off so that
// the peak becomes the brightest the display gets. It is worked out from the largest of a color's
// BT.2020 components and scales all three alike, so a color keeps its hue.
//
// With `keepsWhite`, everything up to the reference white keeps its light and only what is brighter
// is rolled off, however little room is left for it: for a picture that has ordinary colors in it
// beside brighter ones, as a page with a film on it does.
//
// Null for a peak no brighter than the display's, which needs nothing. See services/color.md, HDR.
Export sk_sp<SkColorFilter> toneMap(float peak, float headroom = 1, bool keepsWhite = false);
} // namespace desktop::drawing

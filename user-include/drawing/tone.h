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
#include "include/core/SkRefCnt.h"
#include <desktop/export.h>

namespace desktop::drawing {

// The luminance, in cd/m², that HDR content gives its diffuse white where it does not say, as
// ITU-R BT.2408 has it; and the brightest it holds where it does not say, which most is mastered
// to.
inline constexpr float kReferenceWhite = 203;
inline constexpr float kUsualPeak = 1000;

// What a paint drawing an HDR picture filters its colors with to show it on a display of ordinary
// range: the picture, in a color space of PQ's or HLG's curve, reaches `peak` times its reference
// white, and the display no more than the white itself. The curve is ITU-R BT.2390's: dark and
// middle tones keep their light, and lighter ones are rolled off so that the peak becomes white.
// It is worked out from the largest of a color's BT.2020 components and scales all three alike,
// so a color keeps its hue.
//
// Null for a peak no brighter than the reference white, which needs nothing. See services/color.md,
// HDR.
Export sk_sp<SkColorFilter> toneMap(float peak);
} // namespace desktop::drawing

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Smoked glass
 *   Desktop Drawing Library
 **********************************************************/
#pragma once
#include "include/core/SkCanvas.h"
#include "include/core/SkImage.h"
#include "include/core/SkRefCnt.h"
#include <desktop/export.h>

namespace desktop::drawing {

// The brightest anything seen through the glass gets, as a share of white in sRGB's curve: dark
// enough that light text over a dark face covering three quarters of it stays readable whatever is
// behind.
inline constexpr float kGlassBrightest = 0.52f;

// `behind` as it is seen through smoked glass: blurred, by a Gaussian of `sigma` of its pixels that
// takes what lies past its edges to mirror what lies within them, a little more colorful, and
// darkened so that white becomes kGlassBrightest and black stays black. The image returned is made
// by `canvas`, smaller than `behind` and to be drawn over all of its area with linear filtering.
// Null where the canvas cannot make one.
Export sk_sp<SkImage> smokedGlass(SkCanvas &canvas, sk_sp<SkImage> behind, float sigma);
} // namespace desktop::drawing

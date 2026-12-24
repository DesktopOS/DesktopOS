/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A color conversion as a table
 *   Desktop Drawing Library
 **********************************************************/
#pragma once
#include "include/core/SkColorFilter.h"
#include "include/core/SkColorSpace.h"
#include "include/core/SkRefCnt.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <desktop/export.h>
#include <memory>
#include <vector>

namespace desktop::drawing {

// A color conversion as a table, for pixels converted on the CPU. Skia works out every pixel's
// curves there, which for an HDR picture through toneMap() takes longer than a film's picture is
// shown for; a table of colors spread through the cube of them, looked up and interpolated between,
// takes a small part of that. The table is what Skia draws those colors as, so there is no second
// conversion to agree with. See services/color.md, HDR.
class Export Cube {
public:
  // From `from`, drawn through `filter` where there is one, to `to`, either space null for sRGB.
  // Null if Skia cannot draw it.
  static std::unique_ptr<Cube> make(sk_sp<SkColorSpace> from, sk_sp<SkColorFilter> filter,
                                    sk_sp<SkColorSpace> to);

  // Whether this is the conversion make() gives for these very objects.
  bool converts(const sk_sp<SkColorSpace> &from, const sk_sp<SkColorFilter> &filter,
                const sk_sp<SkColorSpace> &to) const {
    return (from == from_) && (filter == filter_) && (to == to_);
  }

  // Converts `count` opaque 0xFFRRGGBB pixels in place.
  void apply(uint32_t *pixels, size_t count) const;

private:
  Cube() = default;

  // Colors along each side of the cube.
  static constexpr int kPoints = 33;

  // Where an eight-bit component lies: the point below it, and how far to the next, in 256ths.
  struct Step {
    uint32_t below = 0;
    uint32_t far = 0;
  };

  sk_sp<SkColorSpace> from_;
  sk_sp<SkColorFilter> filter_;
  sk_sp<SkColorSpace> to_;
  std::array<Step, 256> steps_{};
  // Each color's components sixteen bits apart, so one multiplication scales all three.
  std::vector<uint64_t> colors_;
};
} // namespace desktop::drawing

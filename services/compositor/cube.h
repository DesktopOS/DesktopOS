/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A color conversion as a table
 *   Desktop Compositor
 **********************************************************/
#pragma once
#include "include/core/SkCanvas.h"
#include "include/core/SkColorFilter.h"
#include "include/core/SkColorSpace.h"
#include "include/core/SkImage.h"
#include "include/core/SkPaint.h"
#include "include/core/SkPixmap.h"
#include "include/core/SkSurface.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

// What an output composing on the CPU converts a film's colors with. Skia works out every pixel's
// curves there, which for an HDR picture through drawing::toneMap takes longer than the picture is
// shown for; a table of colors spread through the cube of them, looked up and interpolated between,
// takes a small part of that. The table is what Skia draws those colors as, so there is no second
// conversion to agree with. See services/color.md, Composition.
namespace desktop::compositor {

class Cube {
public:
  // From `from`, drawn through `filter` where there is one, to `to`, either null for sRGB. Null if
  // Skia cannot draw it.
  static std::unique_ptr<Cube> make(sk_sp<SkColorSpace> from, sk_sp<SkColorFilter> filter,
                                    sk_sp<SkColorSpace> to) {
    std::vector<std::array<float, 4>> colors;
    colors.reserve(static_cast<size_t>(kPoints) * kPoints * kPoints);
    auto at = [](int point) { return static_cast<float>(point) / (kPoints - 1); };
    for (int red = 0; red < kPoints; ++red) {
      for (int green = 0; green < kPoints; ++green) {
        for (int blue = 0; blue < kPoints; ++blue) {
          colors.push_back({at(red), at(green), at(blue), 1});
        }
      }
    }
    auto described = [](SkColorType type, sk_sp<SkColorSpace> space) {
      return SkImageInfo::Make(kPoints * kPoints, kPoints, type, kOpaque_SkAlphaType,
                               space ? std::move(space) : SkColorSpace::MakeSRGB());
    };
    SkPixmap source(described(kRGBA_F32_SkColorType, from), colors.data(),
                    sizeof(colors[0]) * kPoints * kPoints);
    std::vector<uint32_t> drawn(colors.size());
    auto surface = SkSurfaces::WrapPixels(described(kBGRA_8888_SkColorType, to), drawn.data(),
                                          sizeof(uint32_t) * kPoints * kPoints);
    auto image = SkImages::RasterFromPixmap(source, nullptr, nullptr);
    if (!surface || !image) {
      return nullptr;
    }
    SkPaint paint;
    paint.setBlendMode(SkBlendMode::kSrc);
    paint.setColorFilter(filter);
    surface->getCanvas()->drawImage(image, 0, 0, SkSamplingOptions(), &paint);

    auto cube = std::unique_ptr<Cube>(new Cube);
    cube->from_ = std::move(from);
    cube->filter_ = std::move(filter);
    cube->to_ = std::move(to);
    cube->colors_.reserve(drawn.size());
    for (auto pixel : drawn) {
      cube->colors_.push_back(spread(pixel));
    }
    for (int value = 0; value < 256; ++value) {
      auto position = static_cast<float>(value) * (kPoints - 1) / 255;
      auto below = std::min(static_cast<int>(position), kPoints - 2);
      cube->steps_[static_cast<size_t>(value)] = {
          static_cast<uint32_t>(below),
          static_cast<uint32_t>(std::lround((position - static_cast<float>(below)) * 256))};
    }
    return cube;
  }

  // Whether this is the conversion make() gives for these very objects.
  bool converts(const sk_sp<SkColorSpace> &from, const sk_sp<SkColorFilter> &filter,
                const sk_sp<SkColorSpace> &to) const {
    return (from == from_) && (filter == filter_) && (to == to_);
  }

  // Converts `count` opaque 0xFFRRGGBB pixels in place.
  void apply(uint32_t *pixels, size_t count) const {
    // The tetrahedron of the cell's corners a color is in: from the corner below it, along the
    // component it is furthest along first, to the one above it. Each component's distance and what
    // a step along it adds to the index are one number, so the three sort without a branch, which
    // no processor could predict.
    constexpr uint32_t kRed = kPoints * kPoints, kGreen = kPoints, kBlue = 1;
    static_assert(kRed < 0x10000);
    for (size_t index = 0; index < count; ++index) {
      auto pixel = pixels[index];
      auto red = steps_[(pixel >> 16) & 0xff];
      auto green = steps_[(pixel >> 8) & 0xff];
      auto blue = steps_[pixel & 0xff];
      auto alongRed = (red.far << 16) | kRed;
      auto alongGreen = (green.far << 16) | kGreen;
      auto alongBlue = (blue.far << 16) | kBlue;
      auto first = std::max(std::max(alongRed, alongGreen), alongBlue);
      auto third = std::min(std::min(alongRed, alongGreen), alongBlue);
      auto second = alongRed ^ alongGreen ^ alongBlue ^ first ^ third;
      auto farFirst = first >> 16, farSecond = second >> 16, farThird = third >> 16;
      const auto *corner = colors_.data() + red.below * kRed + green.below * kGreen + blue.below;
      // The four weights come to 256, so no component's sum reaches the next's sixteen bits.
      auto sum = *corner * (256 - farFirst);
      corner += first & 0xffff;
      sum += *corner * (farFirst - farSecond);
      corner += second & 0xffff;
      sum += *corner * (farSecond - farThird);
      corner += third & 0xffff;
      sum += *corner * farThird + kHalves;
      pixels[index] = 0xff000000u | (static_cast<uint32_t>(sum >> 24) & 0xff0000u) |
                      (static_cast<uint32_t>(sum >> 16) & 0xff00u) |
                      (static_cast<uint32_t>(sum >> 8) & 0xffu);
    }
  }

private:
  Cube() = default;

  // Colors along each side of the cube.
  static constexpr int kPoints = 33;
  // Half of each component's 256ths, which rounds them.
  static constexpr uint64_t kHalves = 0x0000'0080'0080'0080;

  // A pixel's components sixteen bits apart, so one multiplication scales all three.
  static uint64_t spread(uint32_t pixel) {
    return (uint64_t{pixel & 0xff0000u} << 16) | (uint64_t{pixel & 0xff00u} << 8) | (pixel & 0xffu);
  }

  // Where an eight-bit component lies: the point below it, and how far to the next, in 256ths.
  struct Step {
    uint32_t below = 0;
    uint32_t far = 0;
  };

  sk_sp<SkColorSpace> from_;
  sk_sp<SkColorFilter> filter_;
  sk_sp<SkColorSpace> to_;
  std::array<Step, 256> steps_{};
  std::vector<uint64_t> colors_;
};
} // namespace desktop::compositor

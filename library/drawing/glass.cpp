/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Smoked glass
 *   Desktop Drawing Library
 **********************************************************/
#include "include/core/SkColorFilter.h"
#include "include/core/SkColorSpace.h"
#include "include/core/SkPaint.h"
#include "include/core/SkString.h"
#include "include/core/SkSurface.h"
#include "include/effects/SkImageFilters.h"
#include "include/effects/SkRuntimeEffect.h"
#include <drawing/glass.h>

namespace desktop::drawing {
namespace {

// A blur this wide or narrower is drawn as asked. A wider one is drawn on a picture half the size,
// and so on, since what a blur leaves needs no more pixels than that.
constexpr float kWidest = 3;

// Colors are pushed from their gray by a third, since the darkening and the face drawn over them
// take color away. The curve then falls below them slowly in the dark and more in the light, by the
// largest component, so a color keeps its hue. One brighter than white, as an HDR window's, counts
// as white.
constexpr char kSmoke[] = R"(
uniform half fall;

half4 main(half4 color) {
  half gray = dot(color.rgb, half3(0.2126, 0.7152, 0.0722));
  half3 richer = max(mix(half3(gray), color.rgb, 1.33), half3(0.0));
  half most = max(richer.r, max(richer.g, richer.b));
  half held = min(most, 1.0);
  half share = most > 0.0 ? held / (most * (1.0 + held * fall)) : 1.0;
  return half4(richer * share, color.a);
}
)";

sk_sp<SkColorFilter> smoke() {
  static const auto filter = []() -> sk_sp<SkColorFilter> {
    auto effect = SkRuntimeEffect::MakeForColorFilter(SkString(kSmoke)).effect;
    if (!effect) {
      return nullptr;
    }
    const float fall = 1 / kGlassBrightest - 1;
    auto made = effect->makeColorFilter(SkData::MakeWithCopy(&fall, sizeof(fall)));
    return made ? made->makeWithWorkingColorSpace(SkColorSpace::MakeSRGB()) : nullptr;
  }();
  return filter;
}
} // namespace

sk_sp<SkImage> smokedGlass(SkCanvas &canvas, sk_sp<SkImage> behind, float sigma) {
  if (!behind || !smoke()) {
    return nullptr;
  }
  // Each halving averages two pixels by two, as linear filtering does at exactly half the size.
  while (sigma > kWidest && behind->width() > 8 && behind->height() > 8) {
    auto width = (behind->width() + 1) / 2, height = (behind->height() + 1) / 2;
    auto half = canvas.makeSurface(behind->imageInfo().makeWH(width, height));
    if (!half) {
      return nullptr;
    }
    half->getCanvas()->drawImageRect(behind, SkRect::MakeIWH(width, height),
                                     SkSamplingOptions(SkFilterMode::kLinear));
    behind = half->makeImageSnapshot();
    sigma /= 2;
  }

  auto blurred = canvas.makeSurface(behind->imageInfo());
  if (!blurred) {
    return nullptr;
  }
  SkPaint paint;
  paint.setColorFilter(smoke());
  paint.setImageFilter(SkImageFilters::Blur(sigma, sigma, SkTileMode::kMirror, nullptr,
                                            SkRect::Make(behind->bounds())));
  paint.setBlendMode(SkBlendMode::kSrc);
  blurred->getCanvas()->drawImage(behind, 0, 0, SkSamplingOptions(), &paint);
  return blurred->makeImageSnapshot();
}
} // namespace desktop::drawing

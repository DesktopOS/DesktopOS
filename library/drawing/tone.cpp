/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Tone mapping
 *   Desktop Drawing Library
 **********************************************************/
#include "include/core/SkColorSpace.h"
#include "include/core/SkData.h"
#include "include/core/SkString.h"
#include "include/effects/SkRuntimeEffect.h"
#include <algorithm>
#include <cmath>
#include <drawing/tone.h>

namespace desktop::drawing {
namespace {

// SMPTE ST 2084's code for a light, as a share of its 10000 cd/m², which BT.2390 works in.
float encodePq(float light) {
  auto power = std::pow(light, 0.1593017578125f);
  return std::pow((0.8359375f + 18.8515625f * power) / (1 + 18.6875f * power), 78.84375f);
}

// BT.2390's EETF, in PQ codes as shares of the peak's: the code itself up to the knee, and from
// there a Hermite spline that reaches the display's brightest at the peak, or before it from a knee
// raised to keep white, and is held there. Black is not raised,
// since what the display's black is is not known. The filter works in linear BT.2020, one being the
// reference white, which the display's white shows.
constexpr char kEffect[] = R"(
uniform float white;
uniform float peakCode;
uniform float brightestCode;
uniform float knee;

float encode(float light) {
  float power = pow(light, 0.1593017578125);
  return pow((0.8359375 + 18.8515625 * power) / (1.0 + 18.6875 * power), 78.84375);
}

float decode(float code) {
  float power = pow(code, 0.012683313515655966);
  return pow(max(power - 0.8359375, 0.0) / (18.8515625 - 18.6875 * power), 6.277394636015326);
}

half4 main(half4 color) {
  float3 light = float3(color.rgb);
  float most = max(light.r, max(light.g, light.b));
  float code = encode(max(most, 0.0) * white) / peakCode;
  if (code <= knee) {
    return color;
  }
  float t = min((code - knee) / (1.0 - knee), 1.0);
  float t2 = t * t;
  float t3 = t2 * t;
  float mapped = (2.0 * t3 - 3.0 * t2 + 1.0) * knee + (t3 - 2.0 * t2 + t) * (1.0 - knee) +
                 (3.0 * t2 - 2.0 * t3) * brightestCode;
  mapped = min(mapped, brightestCode);
  return half4(half3(light * (decode(mapped * peakCode) / (white * most))), color.a);
}
)";
} // namespace

sk_sp<SkColorFilter> toneMap(float peak, float headroom, bool keepsWhite) {
  headroom = std::max(headroom, 1.0f);
  if (!(peak > headroom)) {
    return nullptr;
  }
  // The host test checks that it compiles.
  static const auto effect = SkRuntimeEffect::MakeForColorFilter(SkString(kEffect)).effect;
  if (!effect) {
    return nullptr;
  }
  struct Uniforms {
    float white, peakCode, brightestCode, knee;
  } uniforms{};
  uniforms.white = kReferenceWhite / 10000;
  uniforms.peakCode = encodePq(uniforms.white * peak);
  uniforms.brightestCode = encodePq(uniforms.white * headroom) / uniforms.peakCode;
  uniforms.knee = 1.5f * uniforms.brightestCode - 0.5f;
  if (keepsWhite) {
    uniforms.knee = std::max(uniforms.knee, encodePq(uniforms.white) / uniforms.peakCode);
  }
  auto filter = effect->makeColorFilter(SkData::MakeWithCopy(&uniforms, sizeof(uniforms)));
  return filter ? filter->makeWithWorkingColorSpace(
                      SkColorSpace::MakeRGB(SkNamedTransferFn::kLinear, SkNamedGamut::kRec2020))
                : nullptr;
}
} // namespace desktop::drawing

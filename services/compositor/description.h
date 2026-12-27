/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What a window's pixels are
 *   Desktop Compositor
 **********************************************************/
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <display/color.h>
#include <drawing/tone.h>
#include <optional>

#include "include/core/SkColorSpace.h"
#include "modules/skcms/skcms.h"

// A window's color description (Window.setColor's ColorDescription) as the compositor draws its
// buffers: an SkColorSpace Skia converts from, or none for sRGB, which is what a window that says
// nothing is. See services/color.md, Describing a window's pixels.
namespace desktop::compositor::description {

struct Description {
  // Its primaries are those its output prefers, on the output it is drawn on, whatever `named` and
  // `custom` say; with sRGB's curve, the whole of the preferred description.
  bool preferred = false;
  // Its primaries, by name or as chromaticities.
  std::optional<display::color::Named> named = display::color::Named::kSrgb;
  std::optional<display::color::Primaries> custom;
  enum class Transfer {
    kSrgb,
    kLinear,
    kGamma22,
    kBt1886,
    kParametric,
    kPq,
    kHlg,
    kExtendedSrgb,
  };
  Transfer transfer = Transfer::kSrgb;
  // skcms's seven parameters, g, a, b, c, d, e and f, for kParametric.
  std::array<float, 7> parameters{};
  // The luminances of Window.setColor's Luminances, for kPq and kHlg, zero for the usual ones.
  float referenceWhite = 0;
  float peak = 0;
  // How many times its white the brightest is, for kExtendedSrgb.
  float headroom = 1;
};

// The most headroom a description may have: from the least light a display shows as white, 80
// cd/m², to PQ's brightest.
constexpr float kMostHeadroom = 125;

// How many times brighter than its white a window's pixels get: more than one only for HDR.
inline float brightestOf(const Description &described) {
  switch (described.transfer) {
  case Description::Transfer::kExtendedSrgb:
    return described.headroom;
  case Description::Transfer::kPq:
  case Description::Transfer::kHlg:
    break;
  default:
    return 1;
  }
  auto white = described.referenceWhite != 0 ? described.referenceWhite : drawing::kReferenceWhite;
  auto peak = described.peak != 0 ? described.peak : drawing::kUsualPeak;
  return std::max(peak / white, 1.0f);
}

// The matrix from linear RGB to XYZ adapted to D50 that Skia takes, from ours.
inline skcms_Matrix3x3 skcmsOf(const display::color::Matrix &matrix) {
  skcms_Matrix3x3 converted;
  for (size_t row = 0; row < 3; ++row) {
    for (size_t column = 0; column < 3; ++column) {
      converted.vals[row][column] = static_cast<float>(matrix.rows[row][column]);
    }
  }
  return converted;
}

// sRGB's curve carried on to `headroom` times ordinary white, which is then its one
// (display::color::headroomScale). Skia takes a linear light of one as ordinary white, so the curve
// decodes one to the headroom.
inline skcms_TransferFunction extendedCurve(double headroom) {
  auto scale = static_cast<float>(display::color::headroomScale(headroom));
  auto curve = SkNamedTransferFn::kSRGB;
  curve.a *= scale;
  curve.c *= scale;
  curve.d /= scale;
  return curve;
}

// The color space `described` names, on an output that prefers `preferred`, null for sRGB; or
// nothing for one that names none: custom primaries that are no display's
// (display::color::plausible), parameters that are not finite or not a curve Skia can invert as an
// sRGB-like one, luminances that are not zero or 1 to 10000 cd/m², or a headroom outside 1 to
// kMostHeadroom. A description that is sRGB gives null.
//
// In linear light, an HDR space's one is its reference white, and its brighter pixels are more,
// which drawing::toneMap brings back within one.
inline std::optional<sk_sp<SkColorSpace>> colorSpaceOf(const Description &described,
                                                       const sk_sp<SkColorSpace> &preferred) {
  using namespace display::color;
  skcms_Matrix3x3 gamut;
  if (described.preferred) {
    if (described.transfer == Description::Transfer::kSrgb) {
      return preferred && !preferred->isSRGB() ? preferred : nullptr;
    }
    gamut = SkNamedGamut::kSRGB;
    if (preferred && !preferred->toXYZD50(&gamut)) {
      return std::nullopt;
    }
  } else if (described.custom) {
    if (!plausible(*described.custom)) {
      return std::nullopt;
    }
    auto matrix = toXyzD50(*described.custom);
    if (!matrix) {
      return std::nullopt;
    }
    gamut = skcmsOf(*matrix);
  } else {
    switch (described.named.value_or(Named::kSrgb)) {
    case Named::kSrgb:
      gamut = SkNamedGamut::kSRGB;
      break;
    case Named::kDisplayP3:
      gamut = SkNamedGamut::kDisplayP3;
      break;
    case Named::kAdobeRgb:
      gamut = SkNamedGamut::kAdobeRGB;
      break;
    case Named::kBt2020:
      gamut = SkNamedGamut::kRec2020;
      break;
    }
  }
  skcms_TransferFunction transfer;
  switch (described.transfer) {
  case Description::Transfer::kSrgb:
    transfer = SkNamedTransferFn::kSRGB;
    break;
  case Description::Transfer::kLinear:
    transfer = SkNamedTransferFn::kLinear;
    break;
  case Description::Transfer::kGamma22:
    transfer = SkNamedTransferFn::k2Dot2;
    break;
  case Description::Transfer::kBt1886:
    transfer = {2.4f, 1, 0, 0, 0, 0, 0};
    break;
  case Description::Transfer::kParametric: {
    for (auto parameter : described.parameters) {
      if (!std::isfinite(parameter)) {
        return std::nullopt;
      }
    }
    const auto &p = described.parameters;
    transfer = {p[0], p[1], p[2], p[3], p[4], p[5], p[6]};
    skcms_TransferFunction inverse;
    if ((skcms_TransferFunction_getType(&transfer) != skcms_TFType_sRGBish) ||
        !skcms_TransferFunction_invert(&transfer, &inverse)) {
      return std::nullopt;
    }
    break;
  }
  case Description::Transfer::kPq:
  case Description::Transfer::kHlg: {
    auto usable = [](float luminance) {
      return (luminance == 0) || ((luminance >= 1) && (luminance <= 10000));
    };
    if (!usable(described.referenceWhite) || !usable(described.peak)) {
      return std::nullopt;
    }
    auto white =
        described.referenceWhite != 0 ? described.referenceWhite : drawing::kReferenceWhite;
    auto peak = described.peak != 0 ? described.peak : drawing::kUsualPeak;
    transfer = described.transfer == Description::Transfer::kPq ? drawing::pqCurve(white)
                                                                : drawing::hlgCurve(peak, white);
    break;
  }
  case Description::Transfer::kExtendedSrgb:
    if (!(described.headroom >= 1) || (described.headroom > kMostHeadroom)) {
      return std::nullopt;
    }
    transfer = extendedCurve(described.headroom);
    break;
  }
  auto space = SkColorSpace::MakeRGB(transfer, gamut);
  if (!space) {
    return std::nullopt;
  }
  return space->isSRGB() ? nullptr : space;
}

// The color space an output composes in when nothing converts what it shows, so composition
// converts to the display itself: its primaries, or its profile's matrix, taken as responding as
// sRGB does, warmed by the night light's `gains` in its linear RGB; and on extendedCurve where it
// composes with room above white, `headroom` times it. Null for a display taken as sRGB with the
// night light off, which needs nothing.
inline sk_sp<SkColorSpace> displaySpaceOf(const display::color::Characterization &color,
                                          const std::array<double, 3> &gains, double headroom = 1) {
  using namespace display::color;
  auto warm = (gains[0] != 1) || (gains[1] != 1) || (gains[2] != 1);
  if ((color.primaries == kSrgb) && !color.toXyzD50 && !warm && !(headroom > 1)) {
    return nullptr;
  }
  auto matrix = color.toXyzD50 ? color.toXyzD50 : toXyzD50(color.primaries);
  if (!matrix) {
    return nullptr;
  }
  // Warmed linear RGB is the display's times the gains, so XYZ comes from it divided by them.
  for (size_t column = 0; column < 3; ++column) {
    auto gain = gains[column] > 1e-3 ? gains[column] : 1e-3;
    for (size_t row = 0; row < 3; ++row) {
      matrix->rows[row][column] /= gain;
    }
  }
  return SkColorSpace::MakeRGB(headroom > 1 ? extendedCurve(headroom) : SkNamedTransferFn::kSRGB,
                               skcmsOf(*matrix));
}

// The color space an output lit in HDR composes in: `primaries` on extendedCurve. Null for
// primaries that are no display's.
inline sk_sp<SkColorSpace> hdrSpaceOf(const display::color::Primaries &primaries, double headroom) {
  using namespace display::color;
  auto matrix = toXyzD50(primaries);
  if (!matrix) {
    return nullptr;
  }
  return SkColorSpace::MakeRGB(extendedCurve(headroom), skcmsOf(*matrix));
}
} // namespace desktop::compositor::description

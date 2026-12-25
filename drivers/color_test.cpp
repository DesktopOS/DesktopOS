/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Display characterization tests
 *   Desktop Display Drivers
 **********************************************************/
#include <algorithm>
#include <cstdio>
#include <display/color.h>
#include <initializer_list>
#include <vector>

#include "edid_dell.h"

using namespace desktop::display;
using namespace desktop::display::color;

namespace {
int failures = 0;

void check(const char *what, bool held) {
  if (!held) {
    printf("%s\n", what);
    ++failures;
  }
}

bool close(double value, double expected, double tolerance) {
  return (value >= expected - tolerance) && (value <= expected + tolerance);
}

void fixChecksum(std::vector<uint8_t> &bytes) {
  uint8_t sum = 0;
  for (size_t index = 0; index < 127; ++index) {
    sum += bytes[index];
  }
  bytes[127] = static_cast<uint8_t>(-sum);
}

// The Dell's base block with bytes 18 on replaced by `bytes`.
Edid edited(std::initializer_list<uint8_t> bytes) {
  std::vector<uint8_t> base(fixtures::kDellU2515h.begin(), fixtures::kDellU2515h.begin() + 128);
  std::copy(bytes.begin(), bytes.end(), base.begin() + 18);
  fixChecksum(base);
  return parseEdid(base).value();
}
} // namespace

int main() {
  // The three displays the laptop has driven, as their EDIDs give bytes 18 to 34 (the panel's and
  // the Lenovo's from Linux on 2026-11-18).
  auto dell = parseEdid(fixtures::kDellU2515h).value();
  auto panel = edited({0x01, 0x04, 0xa5, 0x1e, 0x11, 0x78, 0x02, 0x78, 0xa5, 0x98, 0x5c, 0x58, 0x8e,
                       0x28, 0x1b, 0x50, 0x54});
  auto lenovo = edited({0x01, 0x04, 0xb5, 0x46, 0x27, 0x78, 0x3a, 0xe5, 0xa5, 0xae, 0x4f, 0x43,
                        0xab, 0x26, 0x0c, 0x50, 0x54});

  check("a display with nothing to say is sRGB",
        characterize(nullptr, false, std::nullopt) == Characterization{});
  check("the Dell is sRGB, as its EDID says",
        characterize(&dell.color, false, std::nullopt) ==
            Characterization{Source::kEdidSrgb, Named::kSrgb, kSrgb});

  auto unsaid = dell;
  unsaid.color.srgbDefault = false;
  check("without its sRGB bit, the Dell is near enough to sRGB to be it",
        characterize(&unsaid.color, false, std::nullopt) ==
            Characterization{Source::kEdidNearSrgb, Named::kSrgb, kSrgb});

  auto panelColor = characterize(&panel.color, false, std::nullopt);
  check("the panel is its EDID's primaries",
        (panelColor.source == Source::kEdid) && !panelColor.named &&
            (panelColor.primaries == primariesOf(panel.color)));
  check("the panel's red is about 0.595, 0.362",
        close(panelColor.primaries.red.x, 0.5947, 0.0001) &&
            close(panelColor.primaries.red.y, 0.3623, 0.0001));
  auto lenovoColor = characterize(&lenovo.color, false, std::nullopt);
  check("the Lenovo is its EDID's primaries", lenovoColor.source == Source::kEdid);

  check("an emulated display is sRGB whatever its EDID says",
        characterize(&lenovo.color, true, std::nullopt) ==
            Characterization{Source::kEmulated, Named::kSrgb, kSrgb});
  check("a chosen space wins, even on an emulated display",
        characterize(&lenovo.color, true, Named::kDisplayP3) ==
            Characterization{Source::kChosen, Named::kDisplayP3, kDisplayP3});

  // EDIDs whose chromaticities describe no display.
  auto unusable = [&](auto edit) {
    auto broken = lenovo;
    edit(broken.color);
    return characterize(&broken.color, false, std::nullopt) ==
           Characterization{Source::kEdidUnusable, Named::kSrgb, kSrgb};
  };
  check("chromaticities of zero describe no display", unusable([](EdidColor &color) {
          color.red = color.green = color.blue = color.white = {};
        }));
  check("red and green swapped describe no display",
        unusable([](EdidColor &color) { std::swap(color.red, color.green); }));
  check("a white outside the primaries describes no display",
        unusable([](EdidColor &color) { color.white = {700, 290}; }));
  check("a white far from daylight's describes no display",
        unusable([](EdidColor &color) { color.white = {440, 410}; }));
  check("a sliver of a gamut describes no display", unusable([](EdidColor &color) {
          color.green = {500, 400};
          color.blue = {450, 380};
        }));
  check("primaries outside the diagram describe no display",
        unusable([](EdidColor &color) { color.green = {100, 1000}; }));
  check("Display P3 and BT.2020, whose reds have no z, are a display's",
        plausible(kDisplayP3) && plausible(kBt2020));
  check("D50's white is a display's",
        plausible({kSrgb.red, kSrgb.green, kSrgb.blue, {0.3457, 0.3585}}));

  // Coverage, in u'v'.
  check("a gamut covers itself", close(coverage(kSrgb, kSrgb), 1.0, 1e-9));
  check("Display P3 covers sRGB", close(coverage(kDisplayP3, kSrgb), 1.0, 1e-9));
  check("sRGB covers about 80% of Display P3", close(coverage(kSrgb, kDisplayP3), 0.7964, 0.0005));
  check("the panel covers about 56% of sRGB",
        close(coverage(panelColor.primaries, kSrgb), 0.5576, 0.0005));
  check("the Lenovo covers nearly all of sRGB and 97% of Display P3",
        close(coverage(lenovoColor.primaries, kSrgb), 0.9989, 0.0005) &&
            close(coverage(lenovoColor.primaries, kDisplayP3), 0.9739, 0.0005));
  // Display P3's red is a hair outside BT.2020's triangle.
  check("BT.2020 covers all but a sliver of Display P3",
        close(coverage(kBt2020, kDisplayP3), 0.99978, 0.00002));

  // Conversions keep white white. sRGB to Display P3 is the matrix both D65 whites give.
  auto matrixNear = [](const Matrix &matrix, const Matrix &expected, double tolerance) {
    for (size_t row = 0; row < 3; ++row) {
      for (size_t column = 0; column < 3; ++column) {
        if (!close(matrix.rows[row][column], expected.rows[row][column], tolerance)) {
          return false;
        }
      }
    }
    return true;
  };
  auto whiteKept = [](const Matrix &matrix) {
    auto white = matrix * std::array<double, 3>{1, 1, 1};
    return close(white[0], 1, 1e-9) && close(white[1], 1, 1e-9) && close(white[2], 1, 1e-9);
  };
  auto same = conversion(kSrgb, kSrgb);
  check("sRGB to sRGB is the identity", same && matrixNear(*same, Matrix::identity(), 1e-9));
  auto toP3 = conversion(kSrgb, kDisplayP3);
  check("sRGB to Display P3 is the known matrix",
        toP3 &&
            matrixNear(
                *toP3,
                {{{{0.8225, 0.1774, 0.0000}, {0.0332, 0.9669, 0.0000}, {0.0171, 0.0724, 0.9108}}}},
                0.0005));
  auto toPanel = conversion(kSrgb, panelColor.primaries);
  check("sRGB to the panel keeps white", toPanel && whiteKept(*toPanel));
  // The panel's white is not D65, so its red alone needs more than all of the panel's red.
  check("sRGB's red is beyond the panel's", toPanel && (toPanel->rows[0][0] > 1));
  auto back = toP3 ? toP3->inverse() : std::nullopt;
  auto there = conversion(kDisplayP3, kSrgb);
  check("a conversion's inverse is the conversion back",
        back && there && matrixNear(*back, *there, 1e-9));
  check("primaries in a line have no matrix",
        !toXyzD50({{0.3, 0.3}, {0.4, 0.4}, {0.5, 0.5}, kD65}));

  // Wide: the Lenovo, Display P3 and Adobe RGB; not the Dell, as sRGB, its own primaries or the
  // panel's.
  check("the Lenovo is wide", wide(lenovoColor));
  check("Display P3 and Adobe RGB are wide",
        wide(characterize(nullptr, false, Named::kDisplayP3)) &&
            wide(characterize(nullptr, false, Named::kAdobeRgb)));
  check("sRGB is not wide", !wide(characterize(&dell.color, false, std::nullopt)));
  Characterization dellOwn{Source::kEdid, std::nullopt, primariesOf(dell.color)};
  check("nor are the Dell's own primaries", !wide(dellOwn));
  check("nor is the panel", !wide(panelColor));

  // Names.
  for (auto named : {Named::kSrgb, Named::kDisplayP3, Named::kAdobeRgb, Named::kBt2020}) {
    check("a name reads back as its space", namedFrom(nameOf(named)) == named);
  }
  check("an unknown name is no space", !namedFrom("automatic"));
  check("a description names its source",
        describe(characterize(&dell.color, false, std::nullopt)) ==
            "sRGB, as its EDID says it shows by default");
  check("an EDID's own primaries are described by them",
        describe(lenovoColor).starts_with("its EDID's primaries: red 0.683 0.311"));

  // HDR10: offered by a display that takes both PQ and BT.2020 RGB, up to the brightest its EDID
  // says, within its own primaries where they are wide.
  auto television = dell.color;
  check("a display without HDR metadata takes no HDR", !hdrOf(television));
  television.hdrTransfers = edid::kHdrSdr | edid::kHdrPq;
  check("nor one that takes PQ without BT.2020", !hdrOf(television));
  television.colorimetry = edid::kColorimetryBt2020Rgb;
  auto usual = hdrOf(television);
  check("an EDID without luminances is taken to reach the usual peak",
        usual && (usual->peak == kUsualPeak) && (usual->black == 0));
  check("a display whose primaries are sRGB's composes in Display P3's",
        usual && (usual->primaries == kDisplayP3));
  television.maxLuminanceCode = 0;
  check("a luminance code of zero says nothing",
        hdrOf(television) && (hdrOf(television)->peak == kUsualPeak));
  television.maxLuminanceCode = 96;
  television.minLuminanceCode = 64;
  auto bright = hdrOf(television);
  check("its luminances are its peak and black",
        bright && close(bright->peak, 400, 0.01) && close(bright->black, 0.252, 0.001));
  auto wideOne = lenovo.color;
  wideOne.hdrTransfers = edid::kHdrPq;
  wideOne.colorimetry = edid::kColorimetryBt2020Rgb;
  check("a wide display composes in its own primaries",
        hdrOf(wideOne) && (hdrOf(wideOne)->primaries == lenovoColor.primaries));

  // ST 2084's reference points, and that decoding undoes encoding.
  check("PQ encodes 100 cd/m² as 0.508", close(pqEncode(100), 0.5081, 0.0001));
  check("PQ encodes 10000 as one", close(pqEncode(10000), 1, 1e-9));
  check("PQ's black is zero", close(pqEncode(0), 0, 1e-6) && (pqDecode(0) == 0));
  for (double light : {0.01, 1.0, 203.0, 1000.0, 4000.0}) {
    check("PQ decodes what it encoded", close(pqDecode(pqEncode(light)) / light, 1, 1e-6));
  }

  // What an output in HDR composes in: one is the brightest, ordinary white the same share of it
  // whatever the headroom, and ordinary values each a constant times what they are elsewhere.
  for (double white : {80.0, 203.0, 480.0}) {
    auto range = rangeOf({kDisplayP3, 1000, 0}, white);
    auto headroom = range.headroom();
    check("one is the brightest", close(headroomDecode(1, headroom), 1, 1e-9));
    check("ordinary white is as bright as asked",
          close(headroomDecode(1 / headroomScale(headroom), headroom) * range.peak, white, 1e-6));
    check("ordinary gray is too",
          close(headroomDecode(0.5 / headroomScale(headroom), headroom) * headroom, srgbDecode(0.5),
                1e-9));
  }
  auto dim = rangeOf({kDisplayP3, 250, 0}, 300);
  check("ordinary white is no brighter than the brightest",
        (dim.white == 250) && (dim.headroom() == 1) && close(headroomScale(1), 1, 1e-9));

  if (failures) {
    printf("%d display color check%s failed.\n", failures, failures == 1 ? "" : "s");
    return 1;
  }
  return 0;
}

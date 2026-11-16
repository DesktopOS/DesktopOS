/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include <base/log.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <unistd.h>

#include "../../services/compositor/wallpaper.h"
#include "pictures.h"

// The Compositor's wallpaper reading and decoding with the PNG and JPEG decoders, which only the
// target's Skia has; the host test covers placement. See services/windows.md#the-desktop.
namespace desktop::wallpaper_test {
namespace {
using compositor::kUnitScale;
using Placement = ui::Wallpaper::Placement;

struct Checks {
  int failures = 0;

  // Logged rather than printed, so a headless run's console says which check failed.
  bool check(bool okay, const char *message) {
    if (!okay) {
      base::logError("Wallpaper check failed: %s.", message);
      ++failures;
    }
    return okay;
  }
};

using test_pictures::kJpeg;
using test_pictures::kPng;

constexpr uint32_t kColor = 0x00123456;

bool near(uint32_t pixel, uint32_t wanted) {
  for (int shift : {0, 8, 16}) {
    if (std::abs(int((pixel >> shift) & 0xff) - int((wanted >> shift) & 0xff)) > 24) {
      return false;
    }
  }
  return true;
}

// Composes `encoded` for a 16x8 output, whose left and right edges should show the two halves.
void halves(Checks &checks, sk_sp<SkData> encoded, Placement placement, const char *what) {
  std::string why;
  auto image =
      compositor::composeWallpaper(std::move(encoded), {16, 8, kUnitScale}, placement, kColor, why);
  if (!checks.check(image != nullptr, what)) {
    base::logError("%s: %s", what, why.c_str());
    return;
  }
  uint32_t pixels[16 * 8] = {};
  checks.check(image->readPixels(SkImageInfo::MakeN32Premul(16, 8), pixels, 16 * 4, 0, 0),
               "a composed wallpaper reads back");
  checks.check(near(pixels[4 * 16 + 1], 0x00ff0000) && near(pixels[4 * 16 + 14], 0x000000ff), what);
}

void decoding(Checks &checks) {
  auto png = SkData::MakeWithoutCopy(kPng, sizeof(kPng));
  auto jpeg = SkData::MakeWithoutCopy(kJpeg, sizeof(kJpeg));
  halves(checks, png, Placement::kFill, "a PNG decodes and fills the screen");
  // At a quarter of its size, which libjpeg-turbo decodes reduced to three eighths.
  halves(checks, jpeg, Placement::kFill, "a JPEG decodes reduced and fills the screen");
  halves(checks, jpeg, Placement::kCenter, "a JPEG decodes whole for its own size");

  std::string why;
  auto text = SkData::MakeWithCString("not a picture");
  checks.check(
      !compositor::composeWallpaper(text, {16, 8, kUnitScale}, Placement::kFill, kColor, why) &&
          !why.empty(),
      "a file that is no picture is refused with a reason");
}

void reading(Checks &checks) {
  std::string why;
  checks.check(!compositor::readWallpaper("/tmp/no-such-wallpaper.png", why) && !why.empty(),
               "a missing file is refused with a reason");

  const char *path = "/tmp/wallpaper-test.png";
  auto *file = std::fopen(path, "wb");
  if (!checks.check(file != nullptr, "the test picture is written")) {
    return;
  }
  auto wrote = std::fwrite(kPng, 1, sizeof(kPng), file);
  std::fclose(file);
  checks.check(wrote == sizeof(kPng), "the whole test picture is written");
  auto read = compositor::readWallpaper(path, why);
  checks.check(read && read->size() == sizeof(kPng) &&
                   read->equals(SkData::MakeWithoutCopy(kPng, sizeof(kPng)).get()),
               "a file is read whole");
  unlink(path);
}
} // namespace
} // namespace desktop::wallpaper_test

int useWallpaper() {
  using namespace desktop::wallpaper_test;
  Checks checks;
  decoding(checks);
  reading(checks);
  return checks.failures;
}

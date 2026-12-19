/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Screenshots
 *   Desktop Test Suite
 **********************************************************/
#include "../shell/screenshots.h"
#include "../../library/window/color.h"
#include "include/codec/SkCodec.h"
#include "include/core/SkBitmap.h"
#include "include/core/SkColorSpace.h"
#include "include/core/SkData.h"
#include <algorithm>
#include <base/executor.h>
#include <base/log.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/system/system.h>
#include <base/timer.h>
#include <base/vmar.h>
#include <cstdint>
#include <cstdlib>
#include <drawing/raster.h>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>
#include <window.rpc.h>
#include <window/window.h>

// The pictures the compositor gives of the screen and a window, when it gives none, and the PNG the
// Shell makes of one. What a person draws a selection over is checked on the build machine. See
// services/windows.md, Screenshots, and apps/shell/README.md#screenshots.
namespace desktop::screenshots_test {
namespace {
namespace screenshots = desktop::shell::screenshots;

constexpr uint32_t kColor = 0x00336699;

struct Checks {
  int failures = 0;
  bool check(bool held, const char *what) {
    if (!held) {
      base::logError("Screenshots: %s.", what);
      ++failures;
    }
    return held;
  }
};

// The pixels of a picture, rows packed, or none if they cannot be read.
std::vector<uint32_t> pixelsOf(const screenshots::Picture &picture) {
  auto bytes = size_t{picture.stride} * picture.height;
  std::vector<uint32_t> pixels;
  if (!bytes || picture.stride < picture.width * sizeof(uint32_t)) {
    return pixels;
  }
  auto mapping = base::Vmar::reserve(kCurrentAddressSpace, bytes);
  const auto *from = reinterpret_cast<const uint8_t *>(mapping.map(
      picture.pages, bytes, MemoryPermissions::kRead, MemoryCache::kWriteBack, 0, mapping.start()));
  for (uint32_t y = 0; y < picture.height; ++y) {
    const auto *row = reinterpret_cast<const uint32_t *>(from + size_t{y} * picture.stride);
    pixels.insert(pixels.end(), row, row + picture.width);
  }
  return pixels;
}

base::Async<SystemCallError> take(rpc::Compositor::Client &compositor, ::ScreenshotSubject subject,
                                  screenshots::Picture &picture) {
  auto request = compositor.screenshotRequest();
  request.setSubject(subject);
  auto answered = co_await request.send();
  if (!answered.ok()) {
    co_return answered.status();
  }
  auto results = answered.results();
  picture = {answered.handles.pages.take(), results.getWidth(), results.getHeight(),
             results.getStride(), window::primariesOf(results.getColor())};
  co_return SystemCallError::kSuccess;
}

// A selection asked for and left waiting, as the Shell's is while a person draws it.
base::Task select(rpc::Compositor::Client &compositor, std::optional<SystemCallError> &answer) {
  screenshots::Picture picture;
  answer = co_await take(compositor, ::ScreenshotSubject::SELECTION, picture);
}

base::Async<bool> fill(window::Window &window) {
  for (;;) {
    auto frame = co_await window.acquire();
    if (!frame.valid()) {
      co_return false;
    }
    auto surface = frame.surface();
    for (uint32_t y = 0; y < surface.height; ++y) {
      auto *row = reinterpret_cast<uint32_t *>(reinterpret_cast<uint8_t *>(surface.pixels) +
                                               size_t{y} * surface.stride);
      std::fill_n(row, surface.width, kColor);
    }
    window::Rectangle all{0, 0, surface.width, surface.height};
    auto committed = co_await window.commit(std::move(frame), &all, 1);
    if (committed != window::CommitResult::kReconfigured) {
      co_return committed == window::CommitResult::kPresented;
    }
  }
}

base::Task exercise(base::Executor &executor, Checks &checks) {
  auto opened = co_await base::openService(executor, "windows");
  if (!checks.check(opened.ok(), "the compositor could not be reached")) {
    executor.stop();
    co_return;
  }
  base::rpc::Client transport(executor, opened.handles.service.take(),
                              rpc::Compositor::kInterfaceId);
  rpc::Compositor::Client compositor(transport);
  transport.start();

  window::Window window(executor), trusted(executor);
  if (checks.check(co_await window.open("Screenshots") && co_await fill(window),
                   "a window to picture did not open")) {
    const auto &configuration = window.configuration();
    auto width = window::pixelsFor(configuration.width, configuration.scale);
    auto height = window::pixelsFor(configuration.height, configuration.scale);
    auto content = size_t{width} * height;
    auto opaque = [](uint32_t pixel) { return (pixel >> 24) == 0xff; };

    // sRGB's numbers are the window's own only where the output composes in sRGB.
    screenshots::Picture screen;
    if (checks.check(co_await take(compositor, ::ScreenshotSubject::SCREEN, screen) ==
                         SystemCallError::kSuccess,
                     "the screen was not pictured")) {
      auto pixels = pixelsOf(screen);
      auto exact = screen.primaries == display::color::kSrgb;
      checks.check(screen.width >= width && screen.height > height, "the screen was not all there");
      checks.check(!pixels.empty() && std::ranges::all_of(pixels, opaque),
                   "a picture of the screen was not opaque");
      checks.check(!exact || std::ranges::count(pixels, 0xff000000 | kColor) >= ptrdiff_t(content),
                   "the window was not in a picture of the screen");
    }

    screenshots::Picture alone;
    if (checks.check(co_await take(compositor, ::ScreenshotSubject::WINDOW, alone) ==
                         SystemCallError::kSuccess,
                     "the window was not pictured")) {
      auto pixels = pixelsOf(alone);
      auto exact = alone.primaries == display::color::kSrgb;
      checks.check(alone.width >= width && alone.height > height && alone.height <= screen.height,
                   "a picture of the window was not it and its frame");
      checks.check(!pixels.empty() && std::ranges::all_of(pixels, opaque),
                   "a window's frame and content were not opaque");
      checks.check(!exact || std::ranges::count(pixels, 0xff000000 | kColor) >= ptrdiff_t(content),
                   "the window's content was not in a picture of it");
    }

    // A title the caption font has no characters for is shown once another font is loaded for it,
    // which nothing says but the caption.
    if (alone.width && checks.check(co_await window.setTitle("日本語"), "a title was refused")) {
      auto before = pixelsOf(alone);
      auto timer = base::Timer::create();
      auto until = base::deadlineAfter(std::chrono::seconds(10));
      auto shown = false;
      while (!shown && base::MonotonicClock::now() < until) {
        screenshots::Picture titled;
        shown = co_await take(compositor, ::ScreenshotSubject::WINDOW, titled) ==
                    SystemCallError::kSuccess &&
                pixelsOf(titled) != before;
        if (!shown) {
          timer.setAfter(std::chrono::milliseconds(10));
          co_await base::Awaitable(executor, timer.handle());
        }
      }
      checks.check(shown, "a title in another font was never shown");
    }

    // One selection at a time, and none while the system asks something, which ends one being
    // drawn.
    std::optional<SystemCallError> selected;
    executor.spawn(select(compositor, selected));
    screenshots::Picture none;
    // The task spawned asks while this waits for its answer, so before the second asks.
    checks.check(co_await take(compositor, ::ScreenshotSubject::SCREEN, none) ==
                     SystemCallError::kSuccess,
                 "the screen was not pictured again");
    checks.check(co_await take(compositor, ::ScreenshotSubject::SELECTION, none) ==
                     SystemCallError::kBusy,
                 "a second selection was not refused");
    checks.check(!selected, "a selection did not wait to be drawn");
    checks.check(co_await take(compositor, ::ScreenshotSubject::SCREEN, none) ==
                     SystemCallError::kSuccess,
                 "the screen was not pictured during a selection");
    if (checks.check(co_await trusted.open("Screenshots trusted", window::Role::kTrusted),
                     "a trusted window did not open")) {
      for (auto subject : {::ScreenshotSubject::SCREEN, ::ScreenshotSubject::WINDOW,
                           ::ScreenshotSubject::SELECTION}) {
        checks.check(co_await take(compositor, subject, none) == SystemCallError::kNotReady,
                     "a trusted window did not keep the screen from being pictured");
      }
      checks.check(selected == SystemCallError::kInterrupted,
                   "a trusted window did not end a selection");
      trusted.close();
    }
  }
  window.close();
  transport.stop();
  executor.stop();
}

// A picture of two pixels, half clear and opaque, saved and read back.
void saving(Checks &checks) {
  checks.check(screenshots::folderOf("~/Screenshots", "/Home") == "/Home/Screenshots" &&
                   screenshots::folderOf("", "") == "/Home/Screenshots" &&
                   screenshots::folderOf("~", "/Home") == "/Home" &&
                   screenshots::folderOf("Pictures/Shots", "/Home") == "/Home/Pictures/Shots" &&
                   screenshots::folderOf("/Volumes/Stick", "/Home") == "/Volumes/Stick",
               "the folder was not the setting's");

  screenshots::Picture picture{base::Pageset::create(4096), 2, 1, 8, display::color::kDisplayP3};
  picture.pages.alloc(0, 4096);
  {
    auto mapping = base::Vmar::reserve(kCurrentAddressSpace, 4096);
    auto *pixels =
        reinterpret_cast<uint32_t *>(mapping.map(picture.pages, 4096, MemoryPermissions::kReadWrite,
                                                 MemoryCache::kWriteBack, 0, mapping.start()));
    pixels[0] = 0x80800000;
    pixels[1] = 0xff102030;
  }
  std::tm when{};
  when.tm_year = 126;
  when.tm_mon = 11;
  when.tm_mday = 8;
  when.tm_hour = 9;
  when.tm_min = 5;
  when.tm_sec = 7;
  const std::string folder = "/tmp/screenshots-test/made";
  auto first = screenshots::save(picture, folder, when);
  auto second = screenshots::save(picture, folder, when);
  checks.check(first.path == folder + "/Screenshot 2026-12-08 09.05.07.png" &&
                   second.path == folder + "/Screenshot 2026-12-08 09.05.07 2.png",
               "two pictures of one second were not both saved");

  auto codec = SkCodec::MakeFromData(SkData::MakeFromFileName(first.path.c_str()));
  if (checks.check(codec != nullptr, "what was saved is no picture")) {
    auto p3 = drawing::spaceOf(display::color::kDisplayP3);
    const auto *space = codec->getInfo().colorSpace();
    checks.check(space && !space->isSRGB(), "a picture did not say what its colors are");
    SkBitmap bitmap;
    bitmap.allocPixels(
        SkImageInfo::Make(codec->dimensions(), kBGRA_8888_SkColorType, kPremul_SkAlphaType, p3));
    checks.check(codec->getPixels(bitmap.pixmap()) == SkCodec::kSuccess,
                 "what was saved could not be decoded");
    auto near = [](uint32_t got, uint32_t wanted) {
      for (int shift : {0, 8, 16, 24}) {
        if (std::abs(int((got >> shift) & 0xff) - int((wanted >> shift) & 0xff)) > 1) {
          return false;
        }
      }
      return true;
    };
    checks.check(bitmap.width() == 2 && bitmap.height() == 1 &&
                     near(*bitmap.getAddr32(0, 0), 0x80800000) &&
                     near(*bitmap.getAddr32(1, 0), 0xff102030),
                 "a saved picture was not the one taken");
  }
  std::error_code ignored;
  std::filesystem::remove_all("/tmp/screenshots-test", ignored);
}
} // namespace
} // namespace desktop::screenshots_test

int useScreenshots() {
  using namespace desktop;
  screenshots_test::Checks checks;
  screenshots_test::saving(checks);
  base::Executor executor;
  executor.spawn(screenshots_test::exercise(executor, checks));
  executor.run();
  executor.drain();
  return checks.failures;
}

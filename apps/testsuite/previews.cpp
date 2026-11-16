/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include "include/core/SkColor.h"
#include "include/core/SkImage.h"
#include "include/core/SkPixmap.h"
#include <algorithm>
#include <base/executor.h>
#include <base/log.h>
#include <base/timer.h>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <sys/stat.h>
#include <ui/files/preview.h>
#include <unistd.h>
#include <vector>

#include "pictures.h"

// Previews decoding pictures in Previewer, started restricted to the one file: each format the
// system decodes reaching the program at the size asked for, upright, text read with its line
// endings made newlines and a long one cut short, and what is neither, or not there, said so. See
// library/ui/files.md#previews.
namespace desktop::preview_test {
namespace {
using ui::files::Preview;
using Status = ui::files::Preview::Status;

struct Checks {
  int failures = 0;

  // Logged rather than printed, so a headless run's console says which check failed.
  bool check(bool okay, const char *message) {
    if (!okay) {
      base::logError("Preview check failed: %s.", message);
      ++failures;
    }
    return okay;
  }
};

bool write(const std::string &path, const uint8_t *bytes, size_t size) {
  auto *file = std::fopen(path.c_str(), "wb");
  if (!file) {
    return false;
  }
  auto wrote = std::fwrite(bytes, 1, size, file);
  std::fclose(file);
  return wrote == size;
}

// A BMP of `width` by `height` pixels of one color, as 24-bit rows from the bottom up.
std::vector<uint8_t> bitmap(uint32_t width, uint32_t height, SkColor color) {
  auto row = (width * 3 + 3) / 4 * 4;
  auto pixels = row * height;
  std::vector<uint8_t> bytes(54 + pixels);
  auto put = [&bytes](size_t at, uint32_t value, int count) {
    for (int i = 0; i < count; ++i) {
      bytes[at + i] = static_cast<uint8_t>(value >> (8 * i));
    }
  };
  bytes[0] = 'B';
  bytes[1] = 'M';
  put(2, static_cast<uint32_t>(bytes.size()), 4);
  put(10, 54, 4);
  put(14, 40, 4);
  put(18, width, 4);
  put(22, height, 4);
  put(26, 1, 2);
  put(28, 24, 2);
  put(34, pixels, 4);
  for (uint32_t y = 0; y < height; ++y) {
    for (uint32_t x = 0; x < width; ++x) {
      auto at = 54 + y * row + x * 3;
      bytes[at] = SkColorGetB(color);
      bytes[at + 1] = SkColorGetG(color);
      bytes[at + 2] = SkColorGetR(color);
    }
  }
  return bytes;
}

// The test JPEG with its one EXIF tag, a pointer to the EXIF directory, made the orientation
// "turned a quarter clockwise" instead: its left half, red, belongs at the top.
std::vector<uint8_t> turnedJpeg() {
  std::vector<uint8_t> bytes(std::begin(test_pictures::kJpeg), std::end(test_pictures::kJpeg));
  const uint8_t pointer[] = {0x87, 0x69, 0x00, 0x04, 0x00, 0x00,
                             0x00, 0x01, 0x00, 0x00, 0x00, 0x1a};
  const uint8_t orientation[] = {0x01, 0x12, 0x00, 0x03, 0x00, 0x00,
                                 0x00, 0x01, 0x00, 0x06, 0x00, 0x00};
  auto found = std::search(bytes.begin(), bytes.end(), std::begin(pointer), std::end(pointer));
  if (found == bytes.end()) {
    return {};
  }
  std::copy(std::begin(orientation), std::end(orientation), found);
  return bytes;
}

bool near(SkColor got, SkColor wanted) {
  return std::abs(int(SkColorGetR(got)) - int(SkColorGetR(wanted))) <= 32 &&
         std::abs(int(SkColorGetG(got)) - int(SkColorGetG(wanted))) <= 32 &&
         std::abs(int(SkColorGetB(got)) - int(SkColorGetB(wanted))) <= 32;
}

// The color at a fraction of the way across and down the preview's pixels.
SkColor colorAt(const Preview &preview, float across, float down) {
  SkPixmap pixels;
  if (!preview.image || !preview.image->peekPixels(&pixels)) {
    return SK_ColorTRANSPARENT;
  }
  return pixels.getColor(static_cast<int>(across * static_cast<float>(pixels.width() - 1)),
                         static_cast<int>(down * static_cast<float>(pixels.height() - 1)));
}

bool sized(const Preview &preview, int width, int height) {
  return preview.image && preview.image->width() == width && preview.image->height() == height;
}

// A decode started and then left to be overtaken by another, as a selection moving on does.
struct Overtaken {
  Preview preview;
  bool started = false, done = false;
};

base::Task overtaken(ui::files::Previewer &previewer, std::string path,
                     std::shared_ptr<Overtaken> into) {
  into->started = true;
  into->preview = co_await previewer.decode(std::move(path), 64, 64);
  into->done = true;
}

base::Task run(base::Executor &executor, ui::files::Previewer &previewer, Checks &checks,
               std::string folder) {
  struct Stop {
    base::Executor &executor;
    ~Stop() { executor.stop(); }
  } stop{executor};
  auto png = folder + "/halves.png";
  auto jpeg = folder + "/halves.jpg";
  auto turned = folder + "/turned.jpg";
  auto bmp = folder + "/green.bmp";
  auto text = folder + "/notes.txt";
  auto binary = folder + "/binary.dat";
  auto log = folder + "/long.log";
  constexpr auto kAvif = "/User/Apps/ImageFixture/colors-animated-8bpc.avif";

  auto preview = co_await previewer.decode(png, 256, 256);
  checks.check(preview.status == Status::Decoded && preview.format == "PNG",
               "a PNG decodes and is named");
  checks.check(preview.width == 64 && preview.height == 32 && sized(preview, 64, 32),
               "at its own size when that fits");
  checks.check(near(colorAt(preview, 0.1f, 0.5f), SK_ColorRED) &&
                   near(colorAt(preview, 0.9f, 0.5f), SK_ColorBLUE),
               "with its pixels as they are");

  preview = co_await previewer.decode(png, 16, 16);
  checks.check(preview.width == 64 && sized(preview, 16, 8),
               "a picture larger than asked for is made smaller, keeping its proportions");
  checks.check(near(colorAt(preview, 0.1f, 0.5f), SK_ColorRED) &&
                   near(colorAt(preview, 0.9f, 0.5f), SK_ColorBLUE),
               "and still shows the picture");

  preview = co_await previewer.decode(jpeg, 32, 32);
  checks.check(preview.status == Status::Decoded && preview.format == "JPEG" &&
                   sized(preview, 32, 16),
               "a JPEG decodes reduced");
  checks.check(near(colorAt(preview, 0.1f, 0.5f), SK_ColorRED) &&
                   near(colorAt(preview, 0.9f, 0.5f), SK_ColorBLUE),
               "and shows the picture");

  preview = co_await previewer.decode(turned, 256, 256);
  checks.check(preview.width == 32 && preview.height == 64 && sized(preview, 32, 64),
               "a JPEG its EXIF orientation turns is given upright");
  checks.check(near(colorAt(preview, 0.5f, 0.1f), SK_ColorRED) &&
                   near(colorAt(preview, 0.5f, 0.9f), SK_ColorBLUE),
               "with its left half at the top");

  preview = co_await previewer.decode(bmp, 256, 256);
  checks.check(preview.status == Status::Decoded && preview.format == "BMP" &&
                   sized(preview, 40, 20) && near(colorAt(preview, 0.5f, 0.5f), SK_ColorGREEN),
               "a BMP decodes");

  preview = co_await previewer.decode(kAvif, 64, 64);
  checks.check(preview.status == Status::Decoded && preview.format == "AVIF" &&
                   preview.width == 150 && preview.height == 150 && sized(preview, 64, 64),
               "an AVIF decodes, its first frame made smaller");

  preview = co_await previewer.decode(text, 64, 64);
  checks.check(preview.status == Status::Decoded && preview.format == "Text" && !preview.image &&
                   preview.text == "First line\nSecond\nThird \xc3\xa9\n" && !preview.partial,
               "text is read, without its byte order mark and with its line endings newlines");

  preview = co_await previewer.decode(binary, 64, 64);
  checks.check(preview.status == Status::Unknown && preview.text.empty(),
               "a file holding NUL is neither a picture nor text");

  preview = co_await previewer.decode(log, 64, 64);
  checks.check(preview.status == Status::Decoded && preview.format == "Text" && preview.partial &&
                   preview.text.size() == ui::files::kLargestPreviewText,
               "of a long text, only the start is read");

  preview = co_await previewer.decode(folder + "/not-there.png", 64, 64);
  checks.check(preview.status == Status::Missing, "a file not there is said to be missing");

  // A decode another overtakes answers Stopped, and the other decodes. The first has begun, as far
  // as its first wait, a turn of the executor before the second does, far too soon to have
  // finished.
  auto first = std::make_shared<Overtaken>();
  executor.spawn(overtaken(previewer, png, first));
  auto timer = base::Timer::create();
  auto until = [&](const bool &flag, std::chrono::milliseconds pause) -> base::Async<bool> {
    for (int tries = 0; tries < 500 && !flag; ++tries) {
      timer.setAfter(pause);
      (void)co_await base::Awaitable(executor, timer.handle());
    }
    co_return flag;
  };
  (void)co_await until(first->started, std::chrono::milliseconds(0));
  preview = co_await previewer.decode(jpeg, 64, 64);
  checks.check(preview.status == Status::Decoded && preview.format == "JPEG",
               "the decode overtaking another decodes");
  (void)co_await until(first->done, std::chrono::milliseconds(10));
  if (!checks.check(first->done && first->preview.status == Status::Stopped &&
                        !first->preview.image,
                    "the one overtaken answers that it was stopped")) {
    base::logError("Overtaken: done %d, status %d.", first->done,
                   static_cast<int>(first->preview.status));
  }
}
} // namespace
} // namespace desktop::preview_test

int usePreviews() {
  using namespace desktop;
  using namespace desktop::preview_test;
  Checks checks;
  auto folder = "/tmp/previews-" + std::to_string(getpid());
  if (!checks.check(mkdir(folder.c_str(), 0700) == 0, "the pictures' folder is made")) {
    return checks.failures;
  }
  auto turned = turnedJpeg();
  auto green = bitmap(40, 20, SK_ColorGREEN);
  const char text[] = "\xef\xbb\xbf"
                      "First line\r\nSecond\rThird \xc3\xa9\n";
  const uint8_t binary[] = {'b', 'i', 'n', 0, 1, 2, 3, '\n'};
  std::string log;
  while (log.size() <= ui::files::kLargestPreviewText) {
    log += "A line of the log, which goes on for a while.\n";
  }
  checks.check(
      write(folder + "/halves.png", test_pictures::kPng, sizeof(test_pictures::kPng)) &&
          write(folder + "/halves.jpg", test_pictures::kJpeg, sizeof(test_pictures::kJpeg)) &&
          !turned.empty() && write(folder + "/turned.jpg", turned.data(), turned.size()) &&
          write(folder + "/green.bmp", green.data(), green.size()) &&
          write(folder + "/notes.txt", reinterpret_cast<const uint8_t *>(text), sizeof(text) - 1) &&
          write(folder + "/binary.dat", binary, sizeof(binary)) &&
          write(folder + "/long.log", reinterpret_cast<const uint8_t *>(log.data()), log.size()),
      "the pictures are written");

  {
    base::Executor executor;
    if (!checks.check(executor.valid(), "an executor is made")) {
      return checks.failures;
    }
    ui::files::Previewer previewer(executor);
    executor.spawn(run(executor, previewer, checks, folder));
    executor.run();
    previewer.stop();
    executor.drain();
  }

  for (const char *name : {"halves.png", "halves.jpg", "turned.jpg", "green.bmp", "notes.txt",
                           "binary.dat", "long.log"}) {
    unlink((folder + "/" + name).c_str());
  }
  rmdir(folder.c_str());
  return checks.failures;
}

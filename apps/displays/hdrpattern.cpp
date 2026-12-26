/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Shows a pattern of known light in HDR
 *   Desktop Applications
 **********************************************************/
#include "include/core/SkCanvas.h"
#include <algorithm>
#include <array>
#include <base/async.h>
#include <base/executor.h>
#include <base/process.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <display/color.h>
#include <drawing/raster.h>
#include <drawing/text.h>
#include <string>
#include <vector>
#include <window/window.h>

// hdrpattern [PEAK]: a window described as HDR whose content reaches PEAK cd/m² (1000), for judging
// by eye how a display shows it. From the top: grays of known light, each named; every light up to
// PEAK, left to right; and red, green and blue at the reference white's light in sRGB's, Display
// P3's and BT.2020's primaries. On a display lit in HDR a gray is as bright as it says, 203 cd/m²
// being as bright as ordinary white beside it while the SDR brightness is that, and the lights go
// on rising to the display's peak. On any other, what is past white is rolled off to it. See
// services/color.md, HDR displays.
namespace {
using namespace desktop::display::color;

constexpr double kLights[] = {10, 50, 100, 203, 300, 400, 600, 800, 1000, 1500, 2000, 4000, 10000};
constexpr double kBackground = 5;

// The PQ codes, eight bits each, of a color whose linear light in BT.2020 is `light`, in cd/m².
SkColor coded(const std::array<double, 3> &light) {
  std::array<uint8_t, 3> code{};
  for (size_t index = 0; index < 3; ++index) {
    code[index] = static_cast<uint8_t>(std::lround(pqEncode(std::max(light[index], 0.0)) * 255));
  }
  return SkColorSetRGB(code[0], code[1], code[2]);
}

SkColor gray(double light) { return coded({light, light, light}); }

// The full primary `channel` of `primaries` as part of a white of the reference white's light.
SkColor primary(const Primaries &primaries, size_t channel) {
  auto matrix = conversion(primaries, kBt2020).value_or(Matrix::identity());
  std::array<double, 3> light{};
  for (size_t row = 0; row < 3; ++row) {
    light[row] = matrix.rows[row][channel] * kOrdinaryWhite;
  }
  return coded(light);
}

void draw(SkCanvas &canvas, float width, float height, float unit, double peak) {
  canvas.clear(gray(kBackground));
  auto text = desktop::drawing::Text::open("Noto Sans", false, 13 * unit);
  auto fill = [&canvas](float left, float top, float right, float bottom, SkColor color) {
    SkPaint paint;
    paint.setColor(color);
    canvas.drawRect(
        SkRect::MakeLTRB(std::round(left), std::round(top), std::round(right), std::round(bottom)),
        paint);
  };
  auto label = [&](const std::string &words, float left, float baseline) {
    if (text) {
      text->draw(canvas, words, static_cast<int32_t>(left), static_cast<int32_t>(baseline),
                 gray(100));
    }
  };

  auto margin = 12 * unit;
  auto line = 20 * unit;
  auto across = width - 2 * margin;
  auto band = std::max((height - 4 * margin - 3 * line) / 3, unit);

  std::vector<double> lights;
  std::ranges::copy_if(kLights, std::back_inserter(lights),
                       [peak](double light) { return light <= peak; });
  auto top = margin;
  auto each = across / static_cast<float>(lights.size());
  for (size_t index = 0; index < lights.size(); ++index) {
    auto left = margin + each * static_cast<float>(index);
    fill(left, top + line, left + each - margin / 2, top + line + band, gray(lights[index]));
    label(std::to_string(std::lround(lights[index])), left, top + line - 6 * unit);
  }

  top += line + band + margin;
  label("0 to " + std::to_string(std::lround(peak)) + " cd/m²", margin, top + line - 6 * unit);
  auto columns = static_cast<int>(across);
  for (int column = 0; column < columns; ++column) {
    auto light = pqDecode(pqEncode(peak) * column / std::max(columns - 1, 1));
    auto left = margin + static_cast<float>(column);
    fill(left, top + line, left + 1, top + line + band, gray(light));
  }

  top += line + band + margin;
  const std::pair<const char *, Primaries> kSpaces[] = {
      {"sRGB", kSrgb}, {"Display P3", kDisplayP3}, {"BT.2020", kBt2020}};
  auto third = across / 3;
  for (size_t index = 0; index < 3; ++index) {
    auto left = margin + third * static_cast<float>(index);
    label(kSpaces[index].first, left, top + line - 6 * unit);
    auto part = (third - margin / 2) / 3;
    for (size_t channel = 0; channel < 3; ++channel) {
      auto from = left + part * static_cast<float>(channel);
      fill(from, top + line, from + part, top + line + band,
           primary(kSpaces[index].second, channel));
    }
  }
}

// Ends the program when the window is closed.
desktop::base::Task watch(desktop::base::Executor &executor, desktop::window::Window &window) {
  std::vector<desktop::window::Event> events;
  while (co_await window.input(events)) {
    if (std::ranges::any_of(events, [](const desktop::window::Event &event) {
          return event.kind == desktop::window::Input::kClose;
        })) {
      break;
    }
  }
  executor.stop();
}

desktop::base::Task show(desktop::base::Executor &executor, desktop::window::Window &window,
                         double peak, int &result) {
  using desktop::window::CommitResult;
  using desktop::window::Window;
  Window::Hdr hdr;
  hdr.referenceWhite = static_cast<float>(kOrdinaryWhite);
  hdr.peak = static_cast<float>(peak);
  if (!co_await window.open("HDR pattern") ||
      !co_await window.setColor(Window::Color::kBt2020, hdr)) {
    fprintf(stderr, "hdrpattern: could not open a window.\n");
    executor.stop();
    co_return;
  }
  result = 0;
  executor.spawn(watch(executor, window));
  for (;;) {
    auto frame = co_await window.acquire();
    if (!frame.valid()) {
      co_return;
    }
    auto pixels = frame.surface();
    auto unit = static_cast<float>(frame.configuration().scale) / desktop::window::kUnitScale;
    if (auto surface = desktop::drawing::wrapRaster(
            {pixels.pixels, pixels.width, pixels.height, pixels.stride})) {
      draw(*surface->getCanvas(), static_cast<float>(pixels.width),
           static_cast<float>(pixels.height), unit, peak);
    }
    desktop::window::Rectangle all{0, 0, pixels.width, pixels.height};
    auto committed = co_await window.commit(std::move(frame), &all, 1);
    if (committed == CommitResult::kFailed ||
        (committed == CommitResult::kPresented && !co_await window.reconfigured())) {
      co_return;
    }
  }
}
} // namespace

int main(int argc, char *argv[], char *[]) {
  auto peak = argc == 2 ? std::strtod(argv[1], nullptr) : kUsualPeak;
  if ((argc > 2) || !(peak >= kOrdinaryWhite) || (peak > 10000)) {
    fprintf(stderr, "usage: hdrpattern [PEAK]\n"
                    "Shows a pattern in HDR with light up to PEAK cd/m², 203 to 10000 (1000).\n");
    return 2;
  }
  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }
  int result = 1;
  desktop::window::Window window(executor);
  executor.spawn(show(executor, window, peak, result));
  executor.run();
  window.stop();
  executor.drain();
  window.close();
  return result;
}

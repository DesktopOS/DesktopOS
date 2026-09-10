#pragma once
#include "drawing.h"
#include <algorithm>
#include <array>
#include <cstdio>
#include <vector>

namespace desktop::demo {
// Paired, alternating order; no timers, transport or logging inside timed sections.
// Each renderer uses the same storage and warmed FreeType faces. Returns false on
// rendering failure. Clock reports monotonic microseconds; report consumes one line.
template <typename Clock, typename Report>
bool compareCPU(font::Bytes bytes, Clock clock, Report report) {
  constexpr uint32_t warmup = 12;
  constexpr uint32_t samples = 60;
  for (uint32_t scale : {120u, 150u, 180u, 240u}) {
    auto title = font::Face::open(bytes, window::pixelsFor(22, scale));
    auto body = font::Face::open(bytes, window::pixelsFor(14, scale));
    if (!title || !body) {
      return false;
    }
    SkiaScene scene(*title, *body);
    for (auto size : {std::pair{317u, 241u}, {640u, 420u}}) {
      auto width = window::pixelsFor(size.first, scale);
      auto height = window::pixelsFor(size.second, scale);
      auto stride = (width + 7) * 4;
      std::vector<uint32_t> pixels(size_t(stride / 4) * height);
      const font::Target target{pixels.data(), width, height, stride};
      std::array<uint64_t, samples> timings[2];
      uint64_t checksum[2] = {};
      for (uint32_t index = 0; index < warmup + samples; ++index) {
        const Drawing drawing{size.first, size.second, scale, (index % 12) * 37u, true};
        for (uint32_t order = 0; order < 2; ++order) {
          auto renderer = (index + order) % 2;
          window::Rectangle ignored;
          const auto start = clock();
          if (renderer) {
            if (!paintRaster(scene, target, drawing, ignored)) {
              return false;
            }
          } else {
            ignored = paint(target, drawing, *title, *body);
          }
          auto elapsed = clock() - start;
          if (index >= warmup) {
            timings[renderer][index - warmup] = elapsed;
          }
          // Observe output outside the timed region, including text and motion.
          for (uint32_t y = 0; y < height; y += 17) {
            for (uint32_t x = 0; x < width; x += 13) {
              checksum[renderer] += pixels[size_t(y) * (stride / 4) + x] & 0xffffff;
            }
          }
        }
      }
      for (uint32_t renderer = 0; renderer < 2; ++renderer) {
        auto &values = timings[renderer];
        std::sort(values.begin(), values.end());
        uint64_t total = 0;
        for (auto value : values) {
          total += value;
        }
        char line[256];
        std::snprintf(line, sizeof(line),
                      "cpu-compare: %s %ux%u logical scale %u, %u samples, mean %llu median %llu "
                      "p95 %llu us, "
                      "raster %llu bytes, checksum %llu",
                      renderer ? "skia" : "native", size.first, size.second, scale, samples,
                      static_cast<unsigned long long>(total / samples),
                      static_cast<unsigned long long>(values[samples / 2]),
                      static_cast<unsigned long long>(values[(samples * 95 + 99) / 100 - 1]),
                      static_cast<unsigned long long>(uint64_t(stride) * height),
                      static_cast<unsigned long long>(checksum[renderer]));
        report(line);
      }
    }
  }
  return true;
}
} // namespace desktop::demo

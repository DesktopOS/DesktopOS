#include "comparison.h"
#include "drawing.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkPicture.h"
#include "include/core/SkPictureRecorder.h"
#include "include/core/SkSurface.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <vector>

namespace {
constexpr uint32_t kGuard = 0x00f12a93;
int failures = 0;
void check(bool condition, const char *message) {
  if (!condition) {
    std::printf("%s\n", message);
    ++failures;
  }
}

struct Image {
  uint32_t width;
  uint32_t height;
  uint32_t stride;
  std::vector<uint32_t> pixels;
  Image(uint32_t wide, uint32_t high)
      : width(wide), height(high), stride(wide + 7), pixels(size_t(stride) * high + 32, kGuard) {}
  desktop::font::Target target() { return {pixels.data() + 16, width, height, stride * 4}; }
  uint32_t *row(uint32_t y) { return pixels.data() + 16 + size_t(y) * stride; }
  bool guardsIntact() {
    if (!std::all_of(pixels.begin(), pixels.begin() + 16, [](auto p) { return p == kGuard; }) ||
        !std::all_of(pixels.end() - 16, pixels.end(), [](auto p) { return p == kGuard; })) {
      return false;
    }
    for (uint32_t y = 0; y < height; ++y) {
      if (!std::all_of(row(y) + width, row(y) + stride, [](auto p) { return p == kGuard; })) {
        return false;
      }
    }
    return true;
  }
};

void recordedScene(desktop::font::Bytes bytes) {
  for (auto scale : {120u, 150u, 180u, 240u}) {
    for (bool paths : {false, true}) {
      const desktop::demo::Drawing drawing{640, 420, scale, 180, true};
      Image expected(desktop::window::pixelsFor(drawing.width, scale),
                     desktop::window::pixelsFor(drawing.height, scale));
      Image replayed(expected.width, expected.height);
      sk_sp<SkPicture> picture;
      {
        auto title = desktop::font::Face::open(bytes, desktop::window::pixelsFor(22, scale));
        auto body = desktop::font::Face::open(bytes, desktop::window::pixelsFor(14, scale));
        check(title && body, "recorded scene fonts failed");
        if (!title || !body) {
          return;
        }
        desktop::demo::SkiaScene scene(*title, *body);
        desktop::window::Rectangle ignored;
        check(paintRaster(scene, expected.target(), drawing, ignored, paths),
              "recorded scene reference failed");
        SkPictureRecorder recorder;
        auto *canvas = recorder.beginRecording(expected.width, expected.height);
        check(scene.paint(*canvas, drawing, expected.width, expected.height, ignored, paths),
              "painting into a recording canvas failed");
        picture = recorder.finishRecordingAsPicture();
      }
      // Playback occurs after both the scene cache and its FreeType faces are destroyed.
      auto target = replayed.target();
      auto surface =
          SkSurfaces::WrapPixels(SkImageInfo::Make(target.width, target.height,
                                                   kBGRA_8888_SkColorType, kOpaque_SkAlphaType),
                                 target.pixels, target.stride);
      check(picture && surface, "recorded scene playback setup failed");
      if (!picture || !surface) {
        return;
      }
      surface->getCanvas()->drawPicture(picture);
      check(replayed.pixels == expected.pixels, "recorded scene differs from direct drawing");
      check(replayed.guardsIntact(), "recorded scene wrote outside bounds or into row padding");
    }
  }
}
} // namespace

int main(int argc, char **argv) {
  std::ifstream file(FONT_DIRECTORY "NotoSans-Regular.ttf", std::ios::binary);
  std::vector<uint8_t> bytes{std::istreambuf_iterator<char>(file),
                             std::istreambuf_iterator<char>()};
  if (bytes.empty()) {
    std::printf("Could not read test font.\n");
    return 1;
  }
  if (argc == 2 && std::strcmp(argv[1], "--compare") == 0) {
    auto clock = [] {
      return uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(
                          std::chrono::steady_clock::now().time_since_epoch())
                          .count());
    };
    return desktop::demo::compareCPU({bytes.data(), bytes.size()}, clock,
                                     [](const char *line) { std::puts(line); })
               ? 0
               : 1;
  }
  recordedScene({bytes.data(), bytes.size()});
  for (int renderer = 0; renderer < 3; ++renderer) {
    for (auto scale : {120u, 150u, 180u, 240u}) {
      auto title = desktop::font::Face::open({bytes.data(), bytes.size()},
                                             desktop::window::pixelsFor(22, scale));
      auto body = desktop::font::Face::open({bytes.data(), bytes.size()},
                                            desktop::window::pixelsFor(14, scale));
      if (!title || !body) {
        return 1;
      }
      desktop::demo::SkiaScene scene(*title, *body);
      Image invalid(16, 16);
      auto badTarget = invalid.target();
      badTarget.stride = 60;
      desktop::window::Rectangle ignored;
      check(!paintRaster(scene, badTarget, {16, 16, scale}, ignored),
            "Skia accepted an undersized stride");
      badTarget = invalid.target();
      badTarget.pixels = nullptr;
      check(!paintRaster(scene, badTarget, {16, 16, scale}, ignored),
            "Skia accepted null pixel storage");
      check(std::all_of(invalid.pixels.begin(), invalid.pixels.end(),
                        [](auto p) { return p == kGuard; }),
            "invalid Skia target was modified");
      for (auto size : {std::pair{1u, 1u}, {35u, 80u}, {317u, 241u}, {640u, 420u}}) {
        Image image(desktop::window::pixelsFor(size.first, scale),
                    desktop::window::pixelsFor(size.second, scale));
        Image presented(image.width, image.height);
        desktop::window::Rectangle previous;
        for (uint32_t index = 0; index < 36; ++index) {
          // Different stale contents ensure rendering initializes the entire acquired image.
          for (uint32_t y = 0; y < image.height; ++y) {
            std::fill(image.row(y), image.row(y) + image.width, index * 0x12345);
          }
          const desktop::demo::Drawing drawing{size.first, size.second, scale, index * 37u, true};
          desktop::window::Rectangle motion;
          if (renderer) {
            check(paintRaster(scene, image.target(), drawing, motion, renderer == 2),
                  "Skia rejected a valid target");
            if (renderer == 1) {
              Image reference(image.width, image.height);
              (void)desktop::demo::paint(reference.target(), drawing, *title, *body);
              unsigned maximum = 0;
              for (uint32_t y = 0; y < image.height; ++y) {
                for (uint32_t x = 0; x < image.width; ++x) {
                  for (unsigned shift : {0u, 8u, 16u}) {
                    int a = (image.row(y)[x] >> shift) & 255;
                    int b = (reference.row(y)[x] >> shift) & 255;
                    maximum = std::max(maximum, unsigned(std::abs(a - b)));
                  }
                }
              }
              check(maximum <= 2, "Skia/native RGB difference exceeds blend rounding tolerance");
            }
          } else {
            motion = desktop::demo::paint(image.target(), drawing, *title, *body);
          }
          auto damage = index ? previous.join(motion)
                              : desktop::window::Rectangle{0, 0, image.width, image.height};
          for (uint32_t y = damage.y; y < damage.bottom(); ++y) {
            std::copy(image.row(y) + damage.x, image.row(y) + damage.right(),
                      presented.row(y) + damage.x);
          }
          check(image.pixels == presented.pixels, "partial damage differs from a complete redraw");
          check(image.guardsIntact(), "painting wrote outside bounds or into row padding");
          previous = motion;
        }
        if (renderer == 2) {
          Image baseline(image.width, image.height);
          desktop::window::Rectangle ignored;
          check(paintRaster(scene, baseline.target(), {size.first, size.second, scale, 1295, true},
                            ignored),
                "Skia baseline failed");
          unsigned changed = 0;
          auto left = desktop::window::pixelsFor(20, scale);
          auto top = desktop::window::pixelsFor(108, scale);
          auto right = desktop::window::pixelsFor(size.first > 20 ? size.first - 20 : 0, scale);
          auto bottom = desktop::window::pixelsFor(size.second > 42 ? size.second - 42 : 0, scale);
          for (uint32_t y = 0; y < image.height; ++y) {
            for (uint32_t x = 0; x < image.width; ++x) {
              if (image.row(y)[x] != baseline.row(y)[x]) {
                ++changed;
                check(x >= left && x < right && y >= top && y < bottom,
                      "transformed path escaped the logical viewport");
              }
            }
          }
          if (size.first == 640) {
            check(changed > 500, "Skia capability scene did not draw its paths");
          }
        }
        auto beforePause = image.pixels;
        desktop::window::Rectangle ignored;
        if (renderer) {
          check(paintRaster(scene, image.target(), {size.first, size.second, scale, 1295, false},
                            ignored, renderer == 2),
                "paused Skia failed");
        } else {
          (void)desktop::demo::paint(image.target(), {size.first, size.second, scale, 1295, false},
                                     *title, *body);
        }
        check(image.guardsIntact(), "paused painting wrote outside bounds");
        if (size.first == 640) {
          check(beforePause != image.pixels, "playback state must be visible");
        }
      }
    }
  }
  if (argc >= 2) {
    Image image(960, 630);
    auto title = desktop::font::Face::open({bytes.data(), bytes.size()}, 33);
    auto body = desktop::font::Face::open({bytes.data(), bytes.size()}, 21);
    desktop::demo::SkiaScene scene(*title, *body);
    desktop::window::Rectangle ignored;
    if (argc == 3) {
      (void)paintRaster(scene, image.target(), {640, 420, 180, 180, true}, ignored, true);
    } else {
      (void)desktop::demo::paint(image.target(), {640, 420, 180, 180, true}, *title, *body);
    }
    auto *output = std::fopen(argv[1], "wb");
    if (!output) {
      return 1;
    }
    std::fprintf(output, "P6\n%u %u\n255\n", image.width, image.height);
    for (uint32_t y = 0; y < image.height; ++y) {
      for (uint32_t x = 0; x < image.width; ++x) {
        auto color = image.row(y)[x];
        const unsigned char rgb[] = {static_cast<unsigned char>(color >> 16),
                                     static_cast<unsigned char>(color >> 8),
                                     static_cast<unsigned char>(color)};
        std::fwrite(rgb, 1, 3, output);
      }
    }
    std::fclose(output);
  }
  std::printf("CPU drawing: %d failures\n", failures);
  return failures != 0;
}

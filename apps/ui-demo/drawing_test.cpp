#include "drawing.h"
#include <algorithm>
#include <cstdio>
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
} // namespace

int main(int argc, char **argv) {
  std::ifstream file(FONT_DIRECTORY "NotoSans-Regular.ttf", std::ios::binary);
  std::vector<uint8_t> bytes{std::istreambuf_iterator<char>(file),
                             std::istreambuf_iterator<char>()};
  if (bytes.empty()) {
    std::printf("Could not read test font.\n");
    return 1;
  }
  for (auto scale : {120u, 150u, 180u, 240u}) {
    auto title = desktop::font::Face::open({bytes.data(), bytes.size()},
                                           desktop::window::pixelsFor(22, scale));
    auto body = desktop::font::Face::open({bytes.data(), bytes.size()},
                                          desktop::window::pixelsFor(14, scale));
    if (!title || !body) {
      return 1;
    }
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
        auto motion = desktop::demo::paint(
            image.target(), {size.first, size.second, scale, index * 37u, true}, *title, *body);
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
      auto beforePause = image.pixels;
      (void)desktop::demo::paint(image.target(), {size.first, size.second, scale, 1295, false},
                                 *title, *body);
      check(image.guardsIntact(), "paused painting wrote outside bounds");
      if (size.first == 640) {
        check(beforePause != image.pixels, "playback state must be visible");
      }
    }
  }
  if (argc == 2) {
    Image image(960, 630);
    auto title = desktop::font::Face::open({bytes.data(), bytes.size()}, 33);
    auto body = desktop::font::Face::open({bytes.data(), bytes.size()}, 21);
    (void)desktop::demo::paint(image.target(), {640, 420, 180, 180, true}, *title, *body);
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
  std::printf("Native drawing: %d failures\n", failures);
  return failures != 0;
}

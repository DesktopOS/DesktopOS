#include "drawing.h"
#include <algorithm>
#include <cstdio>

namespace desktop::demo {
namespace {
using window::Rectangle;

Rectangle pixels(int32_t x, int32_t y, uint32_t width, uint32_t height, uint32_t scale,
                 const Rectangle &clip) {
  auto floor = [scale](int64_t value) {
    auto scaled = value * scale;
    return scaled >= 0 ? scaled / 120 : -((-scaled + 119) / 120);
  };
  auto ceil = [scale](int64_t value) {
    auto scaled = value * scale;
    return scaled >= 0 ? (scaled + 119) / 120 : -((-scaled) / 120);
  };
  auto left = std::max<int64_t>(clip.x, floor(x));
  auto top = std::max<int64_t>(clip.y, floor(y));
  auto right = std::min<int64_t>(uint64_t(clip.x) + clip.width, ceil(int64_t(x) + width));
  auto bottom = std::min<int64_t>(uint64_t(clip.y) + clip.height, ceil(int64_t(y) + height));
  if (right <= left || bottom <= top) {
    return {};
  }
  return {uint32_t(left), uint32_t(top), uint32_t(right - left), uint32_t(bottom - top)};
}

void fill(const font::Target &target, Rectangle area, uint32_t color) {
  area = area.meet({0, 0, target.width, target.height});
  for (uint32_t y = area.y; y < area.bottom(); ++y) {
    auto *row = reinterpret_cast<uint32_t *>(reinterpret_cast<uint8_t *>(target.pixels) +
                                             static_cast<size_t>(y) * target.stride);
    std::fill(row + area.x, row + area.right(), color);
  }
}
} // namespace

window::Rectangle paint(const font::Target &target, const Drawing &drawing, font::Face &title,
                        font::Face &body) {
  const Rectangle bounds{0, 0, target.width, target.height};
  auto scale = drawing.scale;
  auto unit = [scale](uint32_t value) { return window::pixelsFor(value, scale); };
  fill(target, bounds, 0x00eceff1);
  font::draw(target, title, "Native drawing", unit(20), unit(38), 0x0022313c, bounds);
  font::draw(target, body, "Resize the window. Press Space to pause or resume.", unit(20), unit(65),
             0x004b5b67, bounds);
  char detail[96];
  std::snprintf(detail, sizeof(detail), "%u x %u logical  |  scale %u/120  |  %s", drawing.width,
                drawing.height, scale, drawing.playing ? "Playing" : "Paused");
  font::draw(target, body, detail, unit(20), unit(88), 0x004b5b67, bounds);

  auto wide = drawing.width > 40 ? drawing.width - 40 : 0;
  auto high = drawing.height > 150 ? drawing.height - 150 : 0;
  auto viewport = pixels(20, 108, wide, high, scale, bounds);
  fill(target, viewport, 0x00ffffff);
  fill(target, pixels(20, 108, wide, 2, scale, viewport), 0x00a7b7c0);
  fill(target, pixels(4, 132, 140, 52, scale, viewport), 0x00dcece7);
  fill(target, pixels(92, 162, 140, 64, scale, viewport), 0x00e4e6f4);
  font::draw(target, body, "Text is clipped at the edges of this drawing area.",
             static_cast<int32_t>(unit(20)) - static_cast<int32_t>(unit(14)), unit(250), 0x003b5361,
             viewport);
  auto travel = uint64_t(wide) + 96;
  auto phase = drawing.tick % (travel * 2);
  auto offset = phase <= travel ? phase : travel * 2 - phase;
  auto x = static_cast<int32_t>(offset) - 76;
  auto moving = pixels(x, 124, 76, 64, scale, viewport);
  fill(target, moving, 0x0012767a);
  fill(target, pixels(x + 8, 132, 60, 48, scale, viewport), 0x004fb8aa);
  auto footer = drawing.height > 18 ? drawing.height - 18 : 0;
  font::draw(target, body, "CPU pixels / clipped shapes / FreeType text", unit(20), unit(footer),
             0x004b5b67, bounds);
  return moving;
}
} // namespace desktop::demo

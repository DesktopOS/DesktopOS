#include "drawing.h"
#include "include/core/SkPathBuilder.h"
#include "include/effects/SkGradient.h"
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

} // namespace

SkiaScene::SkiaScene(font::Face &title, font::Face &body) : title_(title), body_(body) {}

bool SkiaScene::paint(SkCanvas &canvas, const Drawing &drawing, uint32_t pixelWidth,
                      uint32_t pixelHeight, window::Rectangle &moving, bool paths) {
  auto rectangle = [&](Rectangle area, uint32_t color) {
    SkPaint paint;
    paint.setColor(desktop::drawing::opaque(color));
    canvas.drawRect(desktop::drawing::rectangle(area), paint);
  };
  auto text = [&](bool title, std::string_view value, int32_t x, int32_t baseline, uint32_t color,
                  Rectangle clip) {
    SkAutoCanvasRestore restore(&canvas, true);
    canvas.clipRect(desktop::drawing::rectangle(clip));
    (title ? title_ : body_).draw(canvas, value, x, baseline, desktop::drawing::opaque(color));
  };
  const Rectangle bounds{0, 0, pixelWidth, pixelHeight};
  auto scale = drawing.scale;
  auto unit = [scale](uint32_t value) { return window::pixelsFor(value, scale); };
  rectangle(bounds, 0x00eceff1);
  text(true, "Skia drawing", unit(20), unit(38), 0x0022313c, bounds);
  text(false, "Resize the window. Press Space to pause or resume.", unit(20), unit(65), 0x004b5b67,
       bounds);
  char detail[96];
  std::snprintf(detail, sizeof(detail), "%u x %u logical  |  scale %u/120  |  %s", drawing.width,
                drawing.height, scale, drawing.playing ? "Playing" : "Paused");
  text(false, detail, unit(20), unit(88), 0x004b5b67, bounds);

  auto wide = drawing.width > 40 ? drawing.width - 40 : 0;
  auto high = drawing.height > 150 ? drawing.height - 150 : 0;
  auto viewport = pixels(20, 108, wide, high, scale, bounds);
  rectangle(viewport, 0x00ffffff);
  rectangle(pixels(20, 108, wide, 2, scale, viewport), 0x00a7b7c0);
  rectangle(pixels(4, 132, 140, 52, scale, viewport), 0x00dcece7);
  rectangle(pixels(92, 162, 140, 64, scale, viewport), 0x00e4e6f4);
  text(false, "Text is clipped at the edges of this drawing area.",
       static_cast<int32_t>(unit(20)) - static_cast<int32_t>(unit(14)), unit(250), 0x003b5361,
       viewport);
  auto travel = uint64_t(wide) + 96;
  auto phase = drawing.tick % (travel * 2);
  auto offset = phase <= travel ? phase : travel * 2 - phase;
  auto x = static_cast<int32_t>(offset) - 76;
  moving = pixels(x, 124, 76, 64, scale, viewport);
  rectangle(moving, 0x0012767a);
  rectangle(pixels(x + 8, 132, 60, 48, scale, viewport), 0x004fb8aa);
  auto footer = drawing.height > 18 ? drawing.height - 18 : 0;
  text(false, "Skia / clipped shapes / FreeType text", unit(20), unit(footer), 0x004b5b67, bounds);
  if (paths) {
    canvas.save();
    auto scale = drawing.scale / 120.0f;
    canvas.scale(scale, scale);
    canvas.clipRect(SkRect::MakeXYWH(20, 108, drawing.width > 40 ? drawing.width - 40 : 0,
                                     drawing.height > 150 ? drawing.height - 150 : 0));
    canvas.translate(drawing.width * 0.65f, 190);
    canvas.rotate(-18);
    SkPaint paint;
    paint.setAntiAlias(true);
    const SkPoint points[] = {{-60, -50}, {60, 65}};
    const SkColor4f colors[] = {SkColor4f::FromColor(0xe05f62c9), SkColor4f::FromColor(0x9051c6b0)};
    paint.setShader(
        SkShaders::LinearGradient(points, SkGradient({colors, SkTileMode::kClamp}, {})));
    SkPathBuilder path;
    path.moveTo(-60, 25).cubicTo(-95, -85, 70, -90, 65, 15).quadTo(15, 90, -60, 25).close();
    canvas.drawPath(path.detach(), paint);
    paint.setShader(nullptr);
    paint.setColor(0xc022313c);
    paint.setStyle(SkPaint::kStroke_Style);
    paint.setStrokeWidth(2);
    canvas.drawRoundRect(SkRect::MakeXYWH(-70, -60, 150, 135), 15, 15, paint);
    canvas.restore();
  }
  return title_.valid() && body_.valid();
}
} // namespace desktop::demo

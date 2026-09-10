#include "include/core/SkCanvas.h"
#include "include/core/SkImage.h"
#include "include/core/SkPaint.h"
#include "include/core/SkPathBuilder.h"
#include "include/core/SkSurface.h"
#include "include/effects/SkGradient.h"
#include "scene.h"
#include <font/utf8.h>
#include <unordered_map>

namespace desktop::demo {
namespace {
SkRect rectangle(window::Rectangle area) {
  return SkRect::MakeXYWH(area.x, area.y, area.width, area.height);
}
struct Mask {
  sk_sp<SkImage> image;
  int32_t left = 0;
  int32_t top = 0;
  uint32_t advance = 0;
};
using Masks = std::unordered_map<uint64_t, Mask>;
class SkiaPainter final : public ScenePainter {
public:
  SkiaPainter(SkCanvas &canvas, font::Face &title, font::Face &body, Masks &masks)
      : canvas_(canvas), title_(title), body_(body), masks_(masks) {}
  void rectangle(window::Rectangle area, uint32_t color) override {
    SkPaint paint;
    paint.setColor(color | 0xff000000);
    canvas_.drawRect(demo::rectangle(area), paint);
  }
  void text(bool title, std::string_view value, int32_t x, int32_t baseline, uint32_t color,
            window::Rectangle clip) override {
    auto &face = title ? title_ : body_;
    canvas_.save();
    canvas_.clipRect(demo::rectangle(clip));
    SkPaint paint;
    paint.setColor(color | 0xff000000);
    for (size_t offset = 0; offset < value.size();) {
      auto codepoint = font::next(value, offset);
      auto key = uint64_t(codepoint) | (uint64_t(title) << 32);
      auto found = masks_.find(key);
      if (found == masks_.end()) {
        const auto *glyph = face.glyph(codepoint);
        if (!glyph) {
          continue;
        }
        Mask kept{{}, glyph->left, glyph->top, glyph->advance};
        if (glyph->width && glyph->height) {
          SkPixmap mask(SkImageInfo::MakeA8(glyph->width, glyph->height), glyph->coverage,
                        glyph->width);
          kept.image = SkImages::RasterFromPixmapCopy(mask);
          if (!kept.image) {
            failed_ = true;
            break;
          }
        }
        found = masks_.emplace(key, std::move(kept)).first;
      }
      const auto &mask = found->second;
      if (mask.image) {
        canvas_.drawImage(mask.image, x + mask.left, baseline - mask.top, SkSamplingOptions(),
                          &paint);
      }
      x += mask.advance;
    }
    canvas_.restore();
  }
  bool failed() const { return failed_; }

private:
  SkCanvas &canvas_;
  font::Face &title_;
  font::Face &body_;
  Masks &masks_;
  bool failed_ = false;
};
} // namespace
struct SkiaRaster::State {
  font::Face &title;
  font::Face &body;
  Masks masks;
};
SkiaRaster::SkiaRaster(font::Face &title, font::Face &body)
    : state_(std::make_unique<State>(State{title, body, {}})) {}
SkiaRaster::~SkiaRaster() = default;

bool SkiaRaster::paint(const font::Target &target, const Drawing &drawing,
                       window::Rectangle &moving, bool paths) {
  auto surface = SkSurfaces::WrapPixels(
      SkImageInfo::Make(target.width, target.height, kBGRA_8888_SkColorType, kOpaque_SkAlphaType),
      target.pixels, target.stride);
  if (!surface) {
    return false;
  }
  SkiaPainter painter(*surface->getCanvas(), state_->title, state_->body, state_->masks);
  moving = paintScene(painter, drawing, target.width, target.height);
  if (painter.failed()) {
    return false;
  }
  if (paths) {
    auto &canvas = *surface->getCanvas();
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
  return true;
}
} // namespace desktop::demo

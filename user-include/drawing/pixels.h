#pragma once
#include <algorithm>
#include <cmath>
#include <drawing/skia.h>
#include <utility>

namespace desktop::drawing {
// Decorative strokes use the nearest whole device-pixel width, with a minimum of one.
// Extents still use window::pixelsFor, which rounds outward to contain the content.
inline float strokePixels(float units, float scale) {
  return std::max(1.0f, std::round(units * scale));
}

// Pixel alignment for positive axis-aligned scale and translation. Other transforms keep
// their logical geometry. This only changes canvas coordinates; it needs no pixel mapping.
class PixelGrid {
public:
  explicit PixelGrid(const SkCanvas &canvas) {
    const auto &matrix = canvas.getTotalMatrix();
    aligned_ = matrix.isScaleTranslate() && matrix.getScaleX() > 0 && matrix.getScaleY() > 0;
    if (aligned_) {
      sx_ = matrix.getScaleX();
      sy_ = matrix.getScaleY();
      tx_ = matrix.getTranslateX();
      ty_ = matrix.getTranslateY();
    }
  }
  float x(float value) const {
    return aligned_ ? (std::round(value * sx_ + tx_) - tx_) / sx_ : value;
  }
  float y(float value) const {
    return aligned_ ? (std::round(value * sy_ + ty_) - ty_) / sy_ : value;
  }
  float width(float units = 1) const { return aligned_ ? strokePixels(units, sx_) / sx_ : units; }
  float height(float units = 1) const { return aligned_ ? strokePixels(units, sy_) / sy_ : units; }
  SkRect rect(SkRect value) const {
    return SkRect::MakeLTRB(x(value.left()), y(value.top()), x(value.right()), y(value.bottom()));
  }
  // `value` within a picture `size` units big whose corner is at the origin. Each edge is rounded
  // from the nearer side of the picture, so what is symmetric in it stays symmetric, and it comes
  // out the same wherever the picture is. At least a pixel each way.
  SkRect within(SkSize size, SkRect value) const {
    if (!aligned_) {
      return value;
    }
    auto [left, right] = span(value.left(), value.right(), size.width(), sx_, tx_);
    auto [top, bottom] = span(value.top(), value.bottom(), size.height(), sy_, ty_);
    return SkRect::MakeLTRB(left, top, right, bottom);
  }
  // Whether the canvas's transform is one this aligns to.
  bool aligned() const { return aligned_; }

private:
  static std::pair<float, float> span(float from, float to, float size, float scale, float offset) {
    auto pixel = [&](float at) {
      return at * 2 <= size ? std::round(at * scale)
                            : std::round(size * scale) - std::round((size - at) * scale);
    };
    auto first = pixel(from), last = std::max(pixel(to), first + 1);
    auto origin = std::round(offset) - offset;
    return {(origin + first) / scale, (origin + last) / scale};
  }

  bool aligned_ = false;
  float sx_ = 1, sy_ = 1, tx_ = 0, ty_ = 0;
};

// An inside outline with one chosen width on each axis, rather than four separately rounded
// strips. Equal colors draw a rule; light/dark draw a raise or sink. The canvas owns clipping.
inline void edge(SkCanvas &canvas, SkRect bounds, uint32_t light, uint32_t dark, float units = 1) {
  PixelGrid grid(canvas);
  auto r = grid.rect(bounds);
  auto dx = grid.width(units), dy = grid.height(units);
  if (r.width() <= dx || r.height() <= dy) {
    return;
  }
  SkPaint paint;
  paint.setColor(opaque(light));
  canvas.drawRect(SkRect::MakeLTRB(r.left(), r.top(), r.right(), r.top() + dy), paint);
  canvas.drawRect(SkRect::MakeLTRB(r.left(), r.top(), r.left() + dx, r.bottom()), paint);
  paint.setColor(opaque(dark));
  canvas.drawRect(SkRect::MakeLTRB(r.left(), r.bottom() - dy, r.right(), r.bottom()), paint);
  canvas.drawRect(SkRect::MakeLTRB(r.right() - dx, r.top(), r.right(), r.bottom()), paint);
}
} // namespace desktop::drawing

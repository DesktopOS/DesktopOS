#pragma once
#include "include/core/SkCanvas.h"
#include "include/core/SkPaint.h"
#include <desktop/export.h>
#include <font/font.h>
#include <window/geometry.h>

namespace desktop::drawing {
inline SkRect rectangle(window::Rectangle area) {
  return SkRect::MakeXYWH(area.x, area.y, area.width, area.height);
}
inline SkColor opaque(uint32_t rgb) { return rgb | 0xff000000; }

// Owns immutable Skia glyph images. The borrowed face must outlive this object.
// Canvas commands retain their images independently; no canvas is retained here.
class Export Text {
public:
  explicit Text(font::Face &face);
  ~Text();
  Text(const Text &) = delete;
  Text &operator=(const Text &) = delete;
  int32_t draw(SkCanvas &canvas, char32_t codepoint, int32_t pen, int32_t baseline, SkColor color);
  int32_t draw(SkCanvas &canvas, std::string_view text, int32_t pen, int32_t baseline,
               SkColor color);
  int32_t measure(std::string_view text) const;

  // The face's ascent and descent in pixels, for placing a line of text in a box.
  const font::Metrics &metrics() const;
  bool valid() const;

private:
  struct State;
  std::unique_ptr<State> state_;
};
} // namespace desktop::drawing

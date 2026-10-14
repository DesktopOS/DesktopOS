#pragma once
#include "include/core/SkCanvas.h"
#include "include/core/SkPaint.h"
#include <desktop/export.h>
#include <drawing/text.h>
#include <window/geometry.h>

namespace desktop::drawing {
inline SkRect rectangle(window::Rectangle area) {
  return SkRect::MakeXYWH(area.x, area.y, area.width, area.height);
}
inline SkColor opaque(uint32_t rgb) { return rgb | 0xff000000; }

} // namespace desktop::drawing

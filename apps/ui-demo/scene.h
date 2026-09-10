#pragma once
#include "drawing.h"

namespace desktop::demo {
// Demo drawing commands, independent of window leases and pixel storage.
// This is a comparison seam, not a toolkit canvas API.
class ScenePainter {
public:
  virtual ~ScenePainter() = default;
  virtual void rectangle(window::Rectangle area, uint32_t color) = 0;
  virtual void text(bool title, std::string_view value, int32_t x, int32_t baseline, uint32_t color,
                    window::Rectangle clip) = 0;
};
window::Rectangle paintScene(ScenePainter &painter, const Drawing &drawing, uint32_t pixelWidth,
                             uint32_t pixelHeight);
} // namespace desktop::demo

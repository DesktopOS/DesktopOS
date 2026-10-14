#pragma once
#include <drawing/raster.h>
#include <drawing/skia.h>

namespace desktop::demo {

struct Drawing {
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t scale = window::kUnitScale;
  uint64_t tick = 0;
  bool playing = true;
};

// Draws into a caller-owned canvas in pixel coordinates. The text is borrowed and must outlive the
// scene; recreate it when fonts change. Recorded commands keep what they draw with.
class SkiaScene {
public:
  SkiaScene(drawing::Text &title, drawing::Text &body);
  SkiaScene(const SkiaScene &) = delete;
  SkiaScene &operator=(const SkiaScene &) = delete;
  bool paint(SkCanvas &canvas, const Drawing &drawing, uint32_t pixelWidth, uint32_t pixelHeight,
             window::Rectangle &moving, bool paths = false);

private:
  drawing::Text &title_;
  drawing::Text &body_;
};

// CPU presentation adapter. No surface or canvas survives the call; the target
// must remain writable until drawing completes. Failure leaves output unspecified.
bool paintRaster(SkiaScene &scene, const drawing::Raster &target, const Drawing &drawing,
                 window::Rectangle &moving, bool paths = false);

} // namespace desktop::demo

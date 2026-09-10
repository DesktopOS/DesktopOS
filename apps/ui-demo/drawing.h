#pragma once
#include <font/font.h>

namespace desktop::demo {

struct Drawing {
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t scale = window::kUnitScale;
  uint64_t tick = 0;
  bool playing = true;
};

// Fully paints an opaque image and returns the clipped moving object's bounds.
// Damage between two ticks is the union of these bounds. Size, scale and playback
// changes require full damage. Fonts are borrowed and use the drawing's scale.
window::Rectangle paint(const font::Target &target, const Drawing &drawing, font::Face &title,
                        font::Face &body);

// Demo CPU adapter with owned immutable glyph masks. Faces must outlive it;
// recreate it when fonts change. No surface or canvas escapes paint().
class SkiaRaster {
public:
  SkiaRaster(font::Face &title, font::Face &body);
  ~SkiaRaster();
  SkiaRaster(const SkiaRaster &) = delete;
  SkiaRaster &operator=(const SkiaRaster &) = delete;
  bool paint(const font::Target &target, const Drawing &drawing, window::Rectangle &moving,
             bool paths = false);

private:
  struct State;
  std::unique_ptr<State> state_;
};

} // namespace desktop::demo

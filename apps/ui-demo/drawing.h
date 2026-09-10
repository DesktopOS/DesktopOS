#pragma once
#include <font/font.h>

class SkCanvas;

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

// Draws into a caller-owned canvas in pixel coordinates. Faces must outlive the
// scene; recreate it when fonts change. Recorded commands retain their glyph images.
class SkiaScene {
public:
  SkiaScene(font::Face &title, font::Face &body);
  ~SkiaScene();
  SkiaScene(const SkiaScene &) = delete;
  SkiaScene &operator=(const SkiaScene &) = delete;
  bool paint(SkCanvas &canvas, const Drawing &drawing, uint32_t pixelWidth, uint32_t pixelHeight,
             window::Rectangle &moving, bool paths = false);

private:
  struct State;
  std::unique_ptr<State> state_;
};

// CPU presentation adapter. No surface or canvas survives the call; the target
// must remain writable until drawing completes. Failure leaves output unspecified.
bool paintRaster(SkiaScene &scene, const font::Target &target, const Drawing &drawing,
                 window::Rectangle &moving, bool paths = false);

} // namespace desktop::demo

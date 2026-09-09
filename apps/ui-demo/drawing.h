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

} // namespace desktop::demo

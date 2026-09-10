#pragma once
#include <drawing/skia.h>
#include <ui/controls.h>

namespace desktop::ui {
// Text uses a face at 14 * scale pixels. Canvas and text resources remain caller-owned.
Export bool paint(SkCanvas &canvas, const Tree &tree, drawing::Text &text, float scale = 1);
} // namespace desktop::ui

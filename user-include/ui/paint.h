#pragma once
#include <drawing/icons.h>
#include <drawing/skia.h>
#include <optional>
#include <ui/controls.h>

namespace desktop::ui {

// The framework's pictures, found in the Controls icon set (icons/controls.json). Copied out of the
// set, so the set need not outlive them. A picture the set lacks is not drawn, which is also what
// an empty Pictures draws: the controls without their icons.
struct Export Pictures {
  Pictures() = default;
  explicit Pictures(const drawing::Icons &set);

  // The installed set, /Desktop/Icons/Controls.icons, or empty pictures when it cannot be read;
  // drawing::Icons::open has logged why.
  static Pictures installed();

  std::optional<drawing::Icon> battery;
  std::optional<drawing::Icon> charging;
  std::optional<drawing::Icon> check;
  std::optional<drawing::Icon> power;
};

// Text uses a face at 14 * scale pixels. Canvas, text and picture resources remain caller-owned.
Export bool paint(SkCanvas &canvas, const Tree &tree, drawing::Text &text, const Pictures &pictures,
                  float scale = 1);
} // namespace desktop::ui

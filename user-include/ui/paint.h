#pragma once
#include <array>
#include <drawing/icons.h>
#include <drawing/skia.h>
#include <optional>
#include <ui/appearance.h>
#include <ui/controls.h>

namespace desktop::ui {

// The framework's pictures, from the Controls icon set (icons/controls.json). Copied out of the
// set, so the set need not outlive them. Missing pictures are not drawn, as with an empty Pictures,
// which draws the controls without icons.
struct Export Pictures {
  Pictures() = default;
  explicit Pictures(const drawing::Icons &set);

  // The installed set, /Desktop/Icons/Controls.icons, or empty pictures if it cannot be read
  // (drawing::Icons::open logs why).
  static Pictures installed();

  std::optional<drawing::Icon> battery;
  std::optional<drawing::Icon> charging;
  std::optional<drawing::Icon> check;
  std::optional<drawing::Icon> plug;
  std::optional<drawing::Icon> power;

  // The battery's percentage, indexed by digit.
  std::array<std::optional<drawing::Icon>, 10> digits;
};

// `text` is the face for Appearance::ui at `scale`: pixelsFor(size, scale) pixels, where scale is
// in 120ths and `scale` here is that divided by 120. Canvas, text and picture resources remain
// caller-owned.
Export bool paint(SkCanvas &canvas, const Tree &tree, drawing::Text &text, const Pictures &pictures,
                  const Colors &colors, float scale = 1);
} // namespace desktop::ui

#pragma once
#include <drawing/icons.h>
#include <drawing/skia.h>
#include <optional>
#include <ui/appearance.h>
#include <ui/controls.h>
#include <ui/fonts.h>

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
  std::optional<drawing::Icon> brightness;
  std::optional<drawing::Icon> charging;
  std::optional<drawing::Icon> check;
  std::optional<drawing::Icon> plug;
  std::optional<drawing::Icon> power;
  std::optional<drawing::Icon> volume;
  std::optional<drawing::Icon> wireless, wirelessOff, wirelessJoining;
};

// Draws at the scale `faces` were sized for. Canvas, faces and picture resources remain
// caller-owned.
Export bool paint(SkCanvas &canvas, const Tree &tree, Faces &faces, const Pictures &pictures,
                  const Colors &colors);
// Paints only the open combo list at its viewport's local origin. The host owns its window,
// scale and presentation, as for paint(). listViewport supplies the owner-relative placement.
Export bool paintDropDown(SkCanvas &canvas, const Tree &tree, Faces &faces,
                          const Pictures &pictures, const Colors &colors);
// Paints shared scrollbar geometry in logical coordinates without a control tree. The caller
// scales the canvas and supplies hover, held-part and arrow-press state.
Export void paintScrollBar(SkCanvas &canvas, const ScrollBar &bar, const Colors &colors,
                           bool pointed = false, ScrollPart part = ScrollPart::None,
                           bool arrowSunk = false);
// Hover text with a flat border: its lines, wrapped to keep the tooltip at most 320 logical units
// wide. Size includes padding and uses the current face.
Export Rect tooltipSize(std::string_view text, Faces &faces);
Export void paintTooltip(SkCanvas &canvas, std::string_view text, Rect area, Faces &faces,
                         const Colors &colors);
} // namespace desktop::ui

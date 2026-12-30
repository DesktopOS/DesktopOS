#pragma once
#include "layout.h"
#include <algorithm>
#include <cstdint>

namespace desktop::compositor {
// Along one axis of an output `extent` long, where a popup `length` long goes beside an anchor
// from `start` to `end`: after it if it fits there, else before it if it fits there, else on the
// larger side, shortened to fit. `before` tries the sides the other way round. An anchor covering
// the whole extent leaves no side, so the popup is held inside the output over it. Returns where
// the popup starts, and sets `length` to what fits.
inline int64_t besideAnchor(int64_t start, int64_t end, uint32_t extent, uint32_t &length,
                            bool before = false) {
  auto after = std::clamp<int64_t>(end, 0, extent);
  auto ahead = std::clamp<int64_t>(start, 0, extent);
  auto afterRoom = extent - after;
  if (!before && length <= afterRoom) {
    return after;
  }
  if (length <= ahead) {
    return ahead - length;
  }
  if (before && length <= afterRoom) {
    return after;
  }
  if (afterRoom > 0 && (afterRoom > ahead || (afterRoom == ahead && !before))) {
    length = static_cast<uint32_t>(afterRoom);
    return after;
  }
  if (ahead > 0) {
    length = static_cast<uint32_t>(ahead);
    return 0;
  }
  length = std::min(length, extent);
  return 0;
}

// Popup placement in logical output coordinates. Prefer below/above without overlapping the
// anchor; if neither fits, use the larger side and shrink. Horizontally, start at the anchor's left
// edge, held inside the output.
inline Rectangle popupArea(Rectangle output, int32_t x, int32_t y, uint32_t anchorHeight,
                           uint32_t width, uint32_t height) {
  width = std::min(width, output.width);
  auto top = besideAnchor(y, int64_t(y) + anchorHeight, output.height, height);
  auto left = std::clamp<int64_t>(x, 0, output.width - width);
  return {static_cast<int32_t>(left), static_cast<int32_t>(top), width, height};
}

// A submenu's placement in logical output coordinates: right of the anchor, or left of it where
// the right has no room, or the other way round with `left`; if neither fits, the larger side and
// shrink. Vertically, its top level with the anchor's, held inside the output.
inline Rectangle besideArea(Rectangle output, int32_t x, int32_t y, uint32_t anchorWidth,
                            uint32_t width, uint32_t height, bool left = false) {
  height = std::min(height, output.height);
  auto start = besideAnchor(x, int64_t(x) + anchorWidth, output.width, width, left);
  auto top = std::clamp<int64_t>(y, 0, output.height - height);
  return {static_cast<int32_t>(start), static_cast<int32_t>(top), width, height};
}

// Where the compositor places a HUD surface, as Window.hud's placement names it. hudArea places all
// but one over a window, which is that window's content, and one beside a caret, which caretArea
// places.
enum class HudPlace : uint8_t { kLauncher, kNotification, kOver, kToast, kLockedToast, kCaret };

// Whether a surface placed so is what interrupts a person, which takes presses without the
// keyboard.
constexpr bool isToast(HudPlace place) {
  return place == HudPlace::kToast || place == HudPlace::kLockedToast;
}

// A HUD surface's area in logical output coordinates, for content `width` by `height`. `top` is the
// first row below the panel, or zero while a fullscreen window hides it. The launcher is centered
// across, its top edge a fifth of the way down and at least a margin below `top`, so a list that
// grows or shrinks keeps its top where it was: one too tall for the room below is shortened to end
// a margin above the bottom, since its list scrolls, unless that leaves it less than a third of
// the output's height. A notification or a toast is a margin in from the right edge and below
// `top`. Any is held inside the output, moved up before it is shrunk.
inline Rectangle hudArea(Rectangle output, uint32_t top, HudPlace place, uint32_t width,
                         uint32_t height) {
  constexpr uint32_t kMargin = 8;
  width = std::min(width, output.width);
  height = std::min(height, output.height);
  uint64_t x = 0;
  uint64_t y = uint64_t(top) + kMargin;
  if (place == HudPlace::kLauncher) {
    x = (output.width - width) / 2;
    y = std::max<uint64_t>(y, output.height / 5);
    auto room = output.height > y + kMargin ? output.height - y - kMargin : 0;
    if (height > room && room >= output.height / 3) {
      height = static_cast<uint32_t>(room);
    }
  } else {
    x = width + kMargin <= output.width ? output.width - width - kMargin : 0;
  }
  y = std::min<uint64_t>(y, output.height - height);
  return {static_cast<int32_t>(x), static_cast<int32_t>(y), width, height};
}

// The area of a HUD surface beside a caret in logical output coordinates, for content `width` by
// `height`, with `top` as hudArea has it: a gap below the caret, or above it, as a popup goes
// beside its anchor, in the part of the output from `top` down. Where the launcher goes for an
// empty caret, or one that is not in that part.
inline Rectangle caretArea(Rectangle output, uint32_t top, Rectangle caret, uint32_t width,
                           uint32_t height) {
  constexpr uint32_t kGap = 4;
  top = std::min(top, output.height);
  Rectangle part{0, 0, output.width, output.height - top};
  caret.y -= static_cast<int32_t>(top);
  if (caret.meet(part).empty()) {
    return hudArea(output, top, HudPlace::kLauncher, width, height);
  }
  auto area = popupArea(part, caret.x, caret.y - static_cast<int32_t>(kGap),
                        caret.height + 2 * kGap, width, height);
  area.y += static_cast<int32_t>(top);
  return area;
}

// A trusted window's area in logical output coordinates, for content `width` by `height`: centered
// on the output, panel or not, and shrunk to fit it.
inline Rectangle trustedArea(Rectangle output, uint32_t width, uint32_t height) {
  width = std::min(width, output.width);
  height = std::min(height, output.height);
  return {static_cast<int32_t>((output.width - width) / 2),
          static_cast<int32_t>((output.height - height) / 2), width, height};
}
} // namespace desktop::compositor

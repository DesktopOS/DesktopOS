#pragma once
#include "layout.h"
#include <algorithm>
#include <cstdint>

namespace desktop::compositor {
// Popup placement in logical output coordinates. Prefer below/above without overlapping the
// anchor; if neither fits, use the larger side and shrink. An anchor filling the screen leaves
// no side, so the popup is held on screen over the anchor.
inline Rectangle popupArea(Rectangle output, int32_t x, int32_t y, uint32_t anchorHeight,
                           uint32_t width, uint32_t height) {
  width = std::min(width, output.width);
  auto below = std::clamp<int64_t>(int64_t(y) + anchorHeight, 0, output.height);
  auto above = std::clamp<int64_t>(y, 0, output.height);
  int64_t top;
  if (height <= output.height - below) {
    top = below;
  } else if (height <= above) {
    top = above - height;
  } else if (output.height - below >= above && below < output.height) {
    height = output.height - below;
    top = below;
  } else if (above > 0) {
    height = above;
    top = 0;
  } else {
    height = std::min(height, output.height);
    top = 0;
  }
  auto left = std::clamp<int64_t>(x, 0, output.width - width);
  return {static_cast<uint32_t>(left), static_cast<uint32_t>(top), width, height};
}

// Where the compositor places a HUD surface, as Window.hud's placement names it.
enum class HudPlace : uint8_t { kLauncher, kNotification };

// A HUD surface's area in logical output coordinates, for content `width` by `height`. `top` is the
// first row below the panel, or zero while a fullscreen window hides it. The launcher is centered
// across, its top edge a fifth of the way down and at least a margin below `top`, so a list that
// grows or shrinks keeps its top where it was; a notification is a margin in from the right edge
// and below `top`. Either is held inside the output, moved up before it is shrunk.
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
  } else {
    x = width + kMargin <= output.width ? output.width - width - kMargin : 0;
  }
  y = std::min<uint64_t>(y, output.height - height);
  return {static_cast<uint32_t>(x), static_cast<uint32_t>(y), width, height};
}

// A trusted window's area in logical output coordinates, for content `width` by `height`: centered
// on the output, panel or not, and shrunk to fit it.
inline Rectangle trustedArea(Rectangle output, uint32_t width, uint32_t height) {
  width = std::min(width, output.width);
  height = std::min(height, output.height);
  return {(output.width - width) / 2, (output.height - height) / 2, width, height};
}
} // namespace desktop::compositor

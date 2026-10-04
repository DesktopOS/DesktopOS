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
} // namespace desktop::compositor

#pragma once
#include <stdint.h>

namespace desktop {

// Firmware scanout layout. The physical aperture is a separate device register range.
// A zero width denotes an absent descriptor. Pixels contain contiguous, disjoint channels.
struct FramebufferLayout {
  uint32_t width;
  uint32_t height;
  uint32_t stride;
  uint32_t bytesPerPixel;
  uint32_t redMask;
  uint32_t greenMask;
  uint32_t blueMask;
  uint32_t reservedMask;

  static constexpr bool channel(uint32_t mask) {
    if (!mask)
      return false;
    while (!(mask & 1))
      mask >>= 1;
    return !(mask & (mask + 1));
  }

  constexpr bool valid(uint64_t extent) const {
    auto colors = redMask | greenMask | blueMask;
    auto bits = colors | reservedMask;
    return width && height && width <= UINT32_MAX / 4 && bytesPerPixel >= 1 && bytesPerPixel <= 4 &&
           uint64_t{width} * bytesPerPixel <= stride && uint64_t{stride} * height <= extent &&
           channel(redMask) && channel(greenMask) && channel(blueMask) && !(redMask & greenMask) &&
           !(redMask & blueMask) && !(greenMask & blueMask) && !(colors & reservedMask) &&
           (bytesPerPixel == 4 || (bits >> (bytesPerPixel * 8)) == 0);
  }
};
static_assert(sizeof(FramebufferLayout) == 32);
} // namespace desktop

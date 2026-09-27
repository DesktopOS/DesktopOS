#pragma once
#include <desktop/framebuffer.h>
#include <stddef.h>

namespace desktop::firmwarefb {

inline uint32_t channel(uint32_t value, uint32_t mask) {
  auto shift = __builtin_ctz(mask);
  auto maximum = mask >> shift;
  return static_cast<uint32_t>((uint64_t{value} * maximum + 127) / 255) << shift;
}

// Source is packed XRGB8888 RAM; only the clipped rectangle reaches the scanout.
// The caller validates the layout and owns both mappings for the duration of this copy.
inline void copy(const FramebufferLayout &layout, volatile uint8_t *scanout, const uint32_t *source,
                 uint32_t x, uint32_t y, uint32_t width, uint32_t height) {
  if (x >= layout.width || y >= layout.height)
    return;
  if (width > layout.width - x)
    width = layout.width - x;
  if (height > layout.height - y)
    height = layout.height - y;
  const bool native = layout.bytesPerPixel == 4 && layout.redMask == 0xff0000 &&
                      layout.greenMask == 0xff00 && layout.blueMask == 0xff;
  for (uint32_t row = 0; row < height; ++row) {
    auto input = source + size_t{y + row} * layout.width + x;
    auto output = scanout + size_t{y + row} * layout.stride + size_t{x} * layout.bytesPerPixel;
    for (uint32_t column = 0; column < width; ++column) {
      auto pixel = input[column];
      auto packed = native ? pixel & 0xffffff
                           : channel((pixel >> 16) & 255, layout.redMask) |
                                 channel((pixel >> 8) & 255, layout.greenMask) |
                                 channel(pixel & 255, layout.blueMask);
      if (layout.bytesPerPixel == 4 && !(reinterpret_cast<uintptr_t>(output) & 3)) {
        *reinterpret_cast<volatile uint32_t *>(output) = packed;
      } else {
        for (uint32_t byte = 0; byte < layout.bytesPerPixel; ++byte) {
          output[byte] = static_cast<uint8_t>(packed >> (byte * 8));
        }
      }
      output += layout.bytesPerPixel;
    }
  }
}

// Writes black over every visible pixel. Row padding is untouched, as in copy().
inline void clear(const FramebufferLayout &layout, volatile uint8_t *scanout) {
  for (uint32_t row = 0; row < layout.height; ++row) {
    auto output = scanout + size_t{row} * layout.stride;
    for (size_t byte = 0; byte < size_t{layout.width} * layout.bytesPerPixel; ++byte) {
      output[byte] = 0;
    }
  }
}

inline void completeWrites() {
#if defined(__x86_64__)
  asm volatile("sfence" ::: "memory");
#elif defined(__aarch64__)
  asm volatile("dsb sy" ::: "memory");
#endif
}
} // namespace desktop::firmwarefb

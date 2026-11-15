/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Boot splash
 *   Desktop Boot Loader
 **********************************************************/
#include "splash.h"

// The pictures are rendered from artwork/*.svg by tools/render-artwork.py and compiled in, so a
// network boot shows them without fetching more files. All arithmetic is integer: the loader is
// built with -mgeneral-regs-only, since firmware owns the floating-point state.
namespace desktop::efi {
namespace {

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wc23-extensions"
constexpr uint8_t kBackground[] = {
#embed "boot/background.qoi"
};

constexpr uint8_t kLogo[] = {
#embed "boot/logo.qoi"
};
#pragma clang diagnostic pop

// artwork/scene.svg's size, and where in it artwork/logo.svg goes, in the scene's units.
constexpr int64_t kSceneWidth = 1600;
constexpr int64_t kSceneHeight = 900;
constexpr int64_t kLogoX = 468;
constexpr int64_t kLogoY = 300;
constexpr int64_t kLogoWidth = 672;
constexpr int64_t kLogoHeight = 212;

// Painted when the pictures cannot be: the default desktop color, the Standard scheme's in
// library/ui/appearance.json, which the kernel console also uses.
constexpr uint8_t kDesktop[3] = {0x27, 0x31, 0x3b};

// Ordered dithering, so the enlarged gradients do not band when rounded to eight bits.
constexpr uint8_t kBayer[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};

struct Image {
  uint32_t width = 0;
  uint32_t height = 0;
  uint8_t *rgba = nullptr; // Four bytes a pixel, color premultiplied by alpha.
};

void *allocate(BootServices &boot, uint64_t size) {
  void *buffer = nullptr;
  if (boot.allocatePool(MemoryType::kBootServicesData, size, &buffer) != kSuccess) {
    return nullptr;
  }

  return buffer;
}

void release(BootServices &boot, void *buffer) {
  if (buffer) {
    boot.freePool(buffer);
  }
}

uint32_t bigEndian(const uint8_t *at) {
  return (uint32_t{at[0]} << 24) | (uint32_t{at[1]} << 16) | (uint32_t{at[2]} << 8) | at[3];
}

// Decodes the QOI format (qoiformat.org). The input is the build's own, so a malformed one is a
// build mistake; reads still stay within it, and a short one leaves the rest of the image clear.
bool decodeQoi(BootServices &boot, const uint8_t *data, uint64_t size, Image &image) {
  if (size < 22 || data[0] != 'q' || data[1] != 'o' || data[2] != 'i' || data[3] != 'f') {
    return false;
  }

  image.width = bigEndian(data + 4);
  image.height = bigEndian(data + 8);
  uint64_t pixels = uint64_t{image.width} * image.height;
  image.rgba = static_cast<uint8_t *>(allocate(boot, pixels * 4));
  if (!pixels || !image.rgba) {
    return false;
  }

  uint8_t index[64][4] = {};
  uint8_t pixel[4] = {0, 0, 0, 255};
  uint64_t at = 14;
  uint64_t end = size - 8;
  uint32_t run = 0;
  for (uint64_t out = 0; out < pixels; ++out) {
    if (run) {
      --run;
    } else if (at < end) {
      uint8_t tag = data[at++];
      if (tag == 0xfe && at + 3 <= end) {
        pixel[0] = data[at];
        pixel[1] = data[at + 1];
        pixel[2] = data[at + 2];
        at += 3;
      } else if (tag == 0xff && at + 4 <= end) {
        for (unsigned c = 0; c < 4; ++c) {
          pixel[c] = data[at + c];
        }
        at += 4;
      } else if ((tag >> 6) == 0) {
        for (unsigned c = 0; c < 4; ++c) {
          pixel[c] = index[tag][c];
        }
      } else if ((tag >> 6) == 1) {
        pixel[0] = static_cast<uint8_t>(pixel[0] + ((tag >> 4) & 3) - 2);
        pixel[1] = static_cast<uint8_t>(pixel[1] + ((tag >> 2) & 3) - 2);
        pixel[2] = static_cast<uint8_t>(pixel[2] + (tag & 3) - 2);
      } else if ((tag >> 6) == 2 && at < end) {
        int green = (tag & 0x3f) - 32;
        uint8_t next = data[at++];
        pixel[0] = static_cast<uint8_t>(pixel[0] + green - 8 + (next >> 4));
        pixel[1] = static_cast<uint8_t>(pixel[1] + green);
        pixel[2] = static_cast<uint8_t>(pixel[2] + green - 8 + (next & 0xf));
      } else if ((tag >> 6) == 3) {
        run = tag & 0x3f;
      }

      auto *slot = index[(pixel[0] * 3 + pixel[1] * 5 + pixel[2] * 7 + pixel[3] * 11) % 64];
      for (unsigned c = 0; c < 4; ++c) {
        slot[c] = pixel[c];
      }
    }

    auto *to = image.rgba + out * 4;
    for (unsigned c = 0; c < 3; ++c) {
      to[c] = static_cast<uint8_t>((pixel[c] * pixel[3] + 127) / 255);
    }
    to[3] = pixel[3];
  }

  return true;
}

// Area-averages one axis of `from` (8.8 fixed-point channels, `count` pixels `step` apart) into
// `size` pixels of `to`. Each output pixel is the average of the source it covers, weighted by how
// much of each source pixel that is, which shrinks without aliasing and enlarges like a box filter.
void resampleLine(const uint16_t *from, uint32_t count, uint32_t fromStep, uint16_t *to,
                  uint32_t size, uint32_t toStep) {
  for (uint32_t out = 0; out < size; ++out) {
    uint64_t start = (uint64_t{out} * count << 16) / size;
    uint64_t end = (uint64_t{out + 1} * count << 16) / size;
    uint64_t sums[4] = {};
    for (uint64_t in = start >> 16; in < count && (in << 16) < end; ++in) {
      uint64_t left = start > (in << 16) ? start : in << 16;
      uint64_t right = end < ((in + 1) << 16) ? end : (in + 1) << 16;
      for (unsigned c = 0; c < 4; ++c) {
        sums[c] += from[in * fromStep + c] * (right - left);
      }
    }

    for (unsigned c = 0; c < 4; ++c) {
      to[out * toStep + c] = static_cast<uint16_t>((sums[c] + (end - start) / 2) / (end - start));
    }
  }
}

// The logo at `width` by `height`, as 8.8 premultiplied channels. Separable: rows first, then
// columns.
uint16_t *resampleLogo(BootServices &boot, const Image &logo, uint32_t width, uint32_t height) {
  auto *source = static_cast<uint16_t *>(allocate(boot, uint64_t{logo.width} * 8));
  auto *rows = static_cast<uint16_t *>(allocate(boot, uint64_t{width} * logo.height * 8));
  auto *result = static_cast<uint16_t *>(allocate(boot, uint64_t{width} * height * 8));
  if (!source || !rows || !result) {
    release(boot, source);
    release(boot, rows);
    release(boot, result);
    return nullptr;
  }

  for (uint32_t y = 0; y < logo.height; ++y) {
    for (uint32_t x = 0; x < logo.width * 4; ++x) {
      source[x] = static_cast<uint16_t>(logo.rgba[uint64_t{y} * logo.width * 4 + x] << 8);
    }
    resampleLine(source, logo.width, 4, rows + uint64_t{y} * width * 4, width, 4);
  }

  for (uint32_t x = 0; x < width; ++x) {
    resampleLine(rows + x * 4, logo.height, width * 4, result + x * 4, height, width * 4);
  }

  boot.freePool(source);
  boot.freePool(rows);
  return result;
}

// Where a channel's top bits go in a pixel, from its mask: the shift of the lowest bit and the
// number of bits.
struct Channel {
  unsigned shift = 0;
  unsigned width = 0;
};

Channel channelOf(uint32_t mask) {
  Channel channel;
  while (mask && !((mask >> channel.shift) & 1)) {
    ++channel.shift;
  }
  while ((mask >> (channel.shift + channel.width)) & 1) {
    ++channel.width;
  }
  return channel;
}

class Screen {
public:
  Screen(uint64_t framebuffer, const FramebufferLayout &layout)
      : base_(reinterpret_cast<volatile uint8_t *>(framebuffer)), layout_(layout),
        red_(channelOf(layout.redMask)), green_(channelOf(layout.greenMask)),
        blue_(channelOf(layout.blueMask)) {}

  uint32_t pack(uint8_t red, uint8_t green, uint8_t blue) const {
    return place(red_, red) | place(green_, green) | place(blue_, blue);
  }

  void writeRow(uint32_t y, const uint32_t *pixels) {
    auto *at = base_ + uint64_t{y} * layout_.stride;
    if (layout_.bytesPerPixel == 4) {
      auto *words = reinterpret_cast<volatile uint32_t *>(at);
      for (uint32_t x = 0; x < layout_.width; ++x) {
        words[x] = pixels[x];
      }
      return;
    }

    for (uint32_t x = 0; x < layout_.width; ++x) {
      for (unsigned byte = 0; byte < layout_.bytesPerPixel; ++byte) {
        *at++ = static_cast<uint8_t>(pixels[x] >> (byte * 8));
      }
    }
  }

  void fill(uint8_t red, uint8_t green, uint8_t blue) {
    auto value = pack(red, green, blue);
    for (uint32_t y = 0; y < layout_.height; ++y) {
      auto *at = base_ + uint64_t{y} * layout_.stride;
      for (uint32_t x = 0; x < layout_.width; ++x) {
        for (unsigned byte = 0; byte < layout_.bytesPerPixel; ++byte) {
          *at++ = static_cast<uint8_t>(value >> (byte * 8));
        }
      }
    }
  }

private:
  static uint32_t place(Channel channel, uint8_t value) {
    if (!channel.width) {
      return 0;
    }
    auto bits = channel.width < 8 ? value >> (8 - channel.width) : uint32_t{value};
    return bits << channel.shift;
  }

  volatile uint8_t *base_;
  FramebufferLayout layout_;
  Channel red_;
  Channel green_;
  Channel blue_;
};

// Where one screen row or column samples the background: the two source pixels either side of its
// center, and how far toward the second it is, out of 256.
struct Tap {
  uint32_t first;
  uint32_t second;
  uint32_t weight;
};

// `at` is the screen position, `offset` where the scene starts and `scene` its size on screen, and
// `count` the background's size along the same axis.
Tap tapAt(int64_t at, int64_t offset, int64_t scene, uint32_t count) {
  // The center of the screen pixel in the background's pixels, in 16.16, less half a pixel so that
  // the integer part is the pixel to its left or above.
  int64_t position = ((2 * (at - offset) + 1) * int64_t{count} << 16) / (2 * scene) - (1 << 15);
  int64_t last = int64_t{count - 1} << 16;
  position = position < 0 ? 0 : (position > last ? last : position);
  auto first = static_cast<uint32_t>(position >> 16);
  return {first, first + 1 < count ? first + 1 : first,
          static_cast<uint32_t>(position & 0xffff) >> 8};
}
} // namespace

void drawSplash(BootServices &boot, uint64_t framebuffer, const FramebufferLayout &layout) {
  if (!framebuffer || !layout.width) {
    return;
  }

  Screen screen(framebuffer, layout);
  Image background;
  Image logo;
  uint32_t *row = nullptr;
  uint16_t *placed = nullptr;
  Tap *columns = nullptr;

  // Cover the screen with the scene, keeping its proportions and cropping the excess equally from
  // both sides. Sizes are in screen pixels.
  int64_t width = layout.width;
  int64_t height = layout.height;
  int64_t sceneWidth = width;
  int64_t sceneHeight = (width * kSceneHeight + kSceneWidth / 2) / kSceneWidth;
  if (sceneHeight < height) {
    sceneHeight = height;
    sceneWidth = (height * kSceneWidth + kSceneHeight / 2) / kSceneHeight;
  }
  int64_t left = (width - sceneWidth) / 2;
  int64_t top = (height - sceneHeight) / 2;

  int64_t logoLeft = left + kLogoX * sceneWidth / kSceneWidth;
  int64_t logoTop = top + kLogoY * sceneHeight / kSceneHeight;
  auto logoWidth = static_cast<uint32_t>(kLogoWidth * sceneWidth / kSceneWidth);
  auto logoHeight = static_cast<uint32_t>(kLogoHeight * sceneHeight / kSceneHeight);

  bool drawn = false;
  if (decodeQoi(boot, kBackground, sizeof(kBackground), background) &&
      decodeQoi(boot, kLogo, sizeof(kLogo), logo) && logoWidth && logoHeight &&
      (placed = resampleLogo(boot, logo, logoWidth, logoHeight)) &&
      (row = static_cast<uint32_t *>(allocate(boot, uint64_t{layout.width} * 4))) &&
      (columns = static_cast<Tap *>(allocate(boot, uint64_t{layout.width} * sizeof(Tap))))) {
    for (int64_t x = 0; x < width; ++x) {
      columns[x] = tapAt(x, left, sceneWidth, background.width);
    }

    for (int64_t y = 0; y < height; ++y) {
      auto tap = tapAt(y, top, sceneHeight, background.height);
      const auto *above = background.rgba + uint64_t{tap.first} * background.width * 4;
      const auto *below = background.rgba + uint64_t{tap.second} * background.width * 4;
      int64_t logoRow = y - logoTop;
      for (int64_t x = 0; x < width; ++x) {
        // Interpolated between the four nearest pixels, in 8.8.
        auto column = columns[x];
        uint32_t color[3];
        for (unsigned c = 0; c < 3; ++c) {
          auto upper = above[column.first * 4 + c] * (256 - column.weight) +
                       above[column.second * 4 + c] * column.weight;
          auto lower = below[column.first * 4 + c] * (256 - column.weight) +
                       below[column.second * 4 + c] * column.weight;
          color[c] = (upper * (256 - tap.weight) + lower * tap.weight) >> 8;
        }

        int64_t logoColumn = x - logoLeft;
        if (logoRow >= 0 && logoRow < logoHeight && logoColumn >= 0 && logoColumn < logoWidth) {
          const auto *pixel = placed + (uint64_t(logoRow) * logoWidth + uint64_t(logoColumn)) * 4;
          uint32_t alpha = pixel[3];
          for (unsigned c = 0; c < 3; ++c) {
            color[c] = (color[c] * (0xff00 - alpha) + 0x7f80) / 0xff00 + pixel[c];
          }
        }

        uint32_t threshold = kBayer[y & 3][x & 3] * 16 + 8;
        uint8_t channels[3];
        for (unsigned c = 0; c < 3; ++c) {
          auto value = (color[c] + threshold) >> 8;
          channels[c] = static_cast<uint8_t>(value > 255 ? 255 : value);
        }
        row[x] = screen.pack(channels[0], channels[1], channels[2]);
      }

      screen.writeRow(static_cast<uint32_t>(y), row);
    }
    drawn = true;
  }

  if (!drawn) {
    screen.fill(kDesktop[0], kDesktop[1], kDesktop[2]);
  }

  release(boot, background.rgba);
  release(boot, logo.rgba);
  release(boot, row);
  release(boot, placed);
  release(boot, columns);
}
} // namespace desktop::efi

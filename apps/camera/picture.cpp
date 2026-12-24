/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Camera pictures
 *   Desktop Camera Application
 **********************************************************/
#include "picture.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <memory>
#include <turbojpeg.h>

namespace desktop::camera {
namespace {
constexpr int kQuality = 92;

struct CloseTurbo {
  void operator()(void *handle) const { tj3Destroy(handle); }
};
using Turbo = std::unique_ptr<void, CloseTurbo>;

// Whether a call did what it was for: a warning, such as a file that ends early or is padded, still
// leaves a picture.
bool did(const Turbo &turbo, int result) {
  return !result || (tj3GetErrorCode(turbo.get()) == TJERR_WARNING);
}

void copyRow(uint8_t *to, const uint8_t *from, uint32_t width, bool mirrored) {
  if (mirrored) {
    std::reverse_copy(from, from + width, to);
  } else {
    memcpy(to, from, width);
  }
}

// Planes of 4:2:0 chroma from one of each difference, `acrossStep` and `downStep` samples to each
// of the chroma's.
void joinChroma(const uint8_t *blue, const uint8_t *red, uint32_t stride, uint32_t acrossStep,
                uint32_t downStep, uint32_t width, uint32_t height, const Planes &planes,
                bool mirrored) {
  for (uint32_t row = 0; row < height; ++row) {
    auto offset = size_t{row} * downStep * stride;
    auto below = (downStep > 1) ? size_t{stride} : 0;
    auto beside = (acrossStep > 1) ? 1u : 0u;
    auto *to = planes.chroma + size_t{row} * planes.chromaStride;
    auto average = [&](const uint8_t *plane, uint32_t at) {
      const auto *from = plane + offset + size_t{at} * acrossStep;
      return static_cast<uint8_t>(
          (from[0] + from[beside] + from[below] + from[below + beside] + 2) / 4);
    };
    for (uint32_t column = 0; column < width; ++column) {
      auto at = mirrored ? width - 1 - column : column;
      to[size_t{column} * 2] = average(blue, at);
      to[size_t{column} * 2 + 1] = average(red, at);
    }
  }
}

void clearChroma(uint32_t width, uint32_t height, const Planes &planes) {
  for (uint32_t row = 0; row < height; ++row) {
    memset(planes.chroma + size_t{row} * planes.chromaStride, 0x80, size_t{width} * 2);
  }
}

bool drawJpeg(const Format &format, std::span<const uint8_t> bytes, const Planes &planes,
              bool mirrored) {
  Turbo turbo(tj3Init(TJINIT_DECOMPRESS));
  if (!turbo || !did(turbo, tj3DecompressHeader(turbo.get(), bytes.data(), bytes.size()))) {
    return false;
  }
  auto width = static_cast<uint32_t>(std::max(0, tj3Get(turbo.get(), TJPARAM_JPEGWIDTH)));
  auto height = static_cast<uint32_t>(std::max(0, tj3Get(turbo.get(), TJPARAM_JPEGHEIGHT)));
  auto sampling = tj3Get(turbo.get(), TJPARAM_SUBSAMP);
  if ((width != format.width) || (height != format.height)) {
    return false;
  }

  // The luma goes where it is wanted at once unless it is to be turned round.
  auto chromaWidth =
      static_cast<uint32_t>(std::max(0, tj3YUVPlaneWidth(1, static_cast<int>(width), sampling)));
  auto chromaHeight =
      static_cast<uint32_t>(std::max(0, tj3YUVPlaneHeight(1, static_cast<int>(height), sampling)));
  auto gray = sampling == TJSAMP_GRAY;
  auto acrossStep = chromaWidth / std::max(1u, width / 2);
  auto downStep = chromaHeight / std::max(1u, height / 2);
  if (!gray && ((acrossStep < 1) || (acrossStep > 2) || (downStep < 1) || (downStep > 2))) {
    return false;
  }
  std::vector<uint8_t> luma(mirrored ? size_t{width} * height : 0);
  std::vector<uint8_t> chroma(gray ? 0 : size_t{chromaWidth} * chromaHeight * 2);
  std::array<unsigned char *, 3> into{
      mirrored ? luma.data() : planes.luma, gray ? nullptr : chroma.data(),
      gray ? nullptr : chroma.data() + size_t{chromaWidth} * chromaHeight};
  std::array<int, 3> strides{static_cast<int>(mirrored ? width : planes.lumaStride),
                             static_cast<int>(chromaWidth), static_cast<int>(chromaWidth)};
  if (!did(turbo, tj3DecompressToYUVPlanes8(turbo.get(), bytes.data(), bytes.size(), into.data(),
                                            strides.data()))) {
    return false;
  }

  if (mirrored) {
    for (uint32_t row = 0; row < height; ++row) {
      copyRow(planes.luma + size_t{row} * planes.lumaStride, luma.data() + size_t{row} * width,
              width, true);
    }
  }
  if (gray) {
    clearChroma(width / 2, height / 2, planes);
  } else {
    joinChroma(into[1], into[2], chromaWidth, acrossStep, downStep, width / 2, height / 2, planes,
               mirrored);
  }
  return true;
}

void drawYuyv(const Format &format, const uint8_t *bytes, const Planes &planes, bool mirrored) {
  auto stride = size_t{format.width} * 2;
  auto pairs = format.width / 2;
  for (uint32_t row = 0; row < format.height; ++row) {
    const auto *from = bytes + size_t{row} * stride;
    auto *to = planes.luma + size_t{row} * planes.lumaStride;
    for (uint32_t column = 0; column < format.width; ++column) {
      to[column] = from[size_t{mirrored ? format.width - 1 - column : column} * 2];
    }
  }
  for (uint32_t row = 0; row < format.height / 2; ++row) {
    const auto *from = bytes + size_t{row} * 2 * stride;
    auto *to = planes.chroma + size_t{row} * planes.chromaStride;
    for (uint32_t pair = 0; pair < pairs; ++pair) {
      auto at = size_t{mirrored ? pairs - 1 - pair : pair} * 4;
      to[size_t{pair} * 2] = static_cast<uint8_t>((from[at + 1] + from[at + 1 + stride] + 1) / 2);
      to[size_t{pair} * 2 + 1] =
          static_cast<uint8_t>((from[at + 3] + from[at + 3 + stride] + 1) / 2);
    }
  }
}

void drawNv12(const Format &format, const uint8_t *bytes, const Planes &planes, bool mirrored) {
  for (uint32_t row = 0; row < format.height; ++row) {
    copyRow(planes.luma + size_t{row} * planes.lumaStride, bytes + size_t{row} * format.width,
            format.width, mirrored);
  }
  const auto *chroma = bytes + size_t{format.width} * format.height;
  auto pairs = format.width / 2;
  for (uint32_t row = 0; row < format.height / 2; ++row) {
    const auto *from = chroma + size_t{row} * format.width;
    auto *to = planes.chroma + size_t{row} * planes.chromaStride;
    for (uint32_t pair = 0; pair < pairs; ++pair) {
      memcpy(to + size_t{pair} * 2, from + size_t{mirrored ? pairs - 1 - pair : pair} * 2, 2);
    }
  }
}

size_t sizeOf(const Format &format) {
  auto area = size_t{format.width} * format.height;
  switch (format.encoding) {
  case Encoding::kYuyv:
    return area * 2;
  case Encoding::kNv12:
    return area + area / 2;
  case Encoding::kGray:
    return area;
  case Encoding::kMjpeg:
    break;
  }
  return 0;
}

// The same picture, coded again without decoding it, which writes its Huffman tables.
std::vector<uint8_t> rewriteJpeg(std::span<const uint8_t> bytes) {
  Turbo turbo(tj3Init(TJINIT_TRANSFORM));
  tjtransform transform{};
  unsigned char *file = nullptr;
  size_t size = 0;
  std::vector<uint8_t> result;
  if (turbo &&
      did(turbo,
          tj3Transform(turbo.get(), bytes.data(), bytes.size(), 1, &file, &size, &transform)) &&
      file) {
    result.assign(file, file + size);
  }
  tj3Free(file);
  return result;
}
} // namespace

bool draw(const Format &format, std::span<const uint8_t> bytes, const Planes &planes,
          bool mirrored) {
  if (!format.width || !format.height || (format.width & 1) || (format.height & 1)) {
    return false;
  }
  if (format.encoding == Encoding::kMjpeg) {
    return drawJpeg(format, bytes, planes, mirrored);
  }
  if (bytes.size() < sizeOf(format)) {
    return false;
  }
  switch (format.encoding) {
  case Encoding::kYuyv:
    drawYuyv(format, bytes.data(), planes, mirrored);
    return true;
  case Encoding::kNv12:
    drawNv12(format, bytes.data(), planes, mirrored);
    return true;
  case Encoding::kGray:
    for (uint32_t row = 0; row < format.height; ++row) {
      copyRow(planes.luma + size_t{row} * planes.lumaStride,
              bytes.data() + size_t{row} * format.width, format.width, mirrored);
    }
    clearChroma(format.width / 2, format.height / 2, planes);
    return true;
  case Encoding::kMjpeg:
    break;
  }
  return false;
}

std::vector<uint8_t> encode(const Format &format, std::span<const uint8_t> bytes) {
  if (format.encoding == Encoding::kMjpeg) {
    return rewriteJpeg(bytes);
  }

  // Through red, green and blue, since a JPEG file's samples are BT.601's over the full range,
  // whatever the camera's are.
  std::vector<uint8_t> luma(size_t{format.width} * format.height);
  std::vector<uint8_t> chroma(luma.size() / 2);
  Planes planes{luma.data(), format.width, chroma.data(), format.width};
  if (!draw(format, bytes, planes, false)) {
    return {};
  }
  auto kr = format.bt709 ? 0.2126f : 0.299f;
  auto kb = format.bt709 ? 0.0722f : 0.114f;
  auto kg = 1 - kr - kb;
  auto scale = format.fullRange ? 1.0f : 255.0f / 219;
  auto offset = format.fullRange ? 0.0f : 16.0f;
  auto spread = format.fullRange ? 1.0f : 255.0f / 224;
  std::vector<uint8_t> pixels(luma.size() * 3);
  auto clamp = [](float value) {
    return static_cast<uint8_t>(std::lround(std::clamp(value, 0.0f, 255.0f)));
  };
  for (uint32_t row = 0; row < format.height; ++row) {
    for (uint32_t column = 0; column < format.width; ++column) {
      auto at = size_t{row} * format.width + column;
      const auto *pair = chroma.data() + size_t{row / 2} * format.width + size_t{column / 2} * 2;
      auto y = (static_cast<float>(luma[at]) - offset) * scale;
      auto blue = (static_cast<float>(pair[0]) - 128) * spread * 2 * (1 - kb);
      auto red = (static_cast<float>(pair[1]) - 128) * spread * 2 * (1 - kr);
      pixels[at * 3] = clamp(y + red);
      pixels[at * 3 + 1] = clamp(y - (kb * blue + kr * red) / kg);
      pixels[at * 3 + 2] = clamp(y + blue);
    }
  }

  Turbo turbo(tj3Init(TJINIT_COMPRESS));
  unsigned char *file = nullptr;
  size_t size = 0;
  std::vector<uint8_t> result;
  if (turbo && !tj3Set(turbo.get(), TJPARAM_QUALITY, kQuality) &&
      !tj3Set(turbo.get(), TJPARAM_SUBSAMP, TJSAMP_422) &&
      did(turbo, tj3Compress8(turbo.get(), pixels.data(), static_cast<int>(format.width), 0,
                              static_cast<int>(format.height), TJPF_RGB, &file, &size)) &&
      file) {
    result.assign(file, file + size);
  }
  tj3Free(file);
  return result;
}
} // namespace desktop::camera

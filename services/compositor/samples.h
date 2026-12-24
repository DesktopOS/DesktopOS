/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Video samples made into pixels
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

// Window buffers of video samples (PixelFormat nv12 and p010 in window.capnp) made into pixels on
// the CPU, for an output composing there and for a GPU that cannot sample the planes; the GPU
// composing converts them as it samples them. See services/windows.md, Buffers of video samples.
namespace desktop::compositor {

// How a buffer's samples become colors: the matrix, as Window.acquire's SampleMatrix numbers it
// (BT.601, BT.709 or BT.2020's non-constant luminance); whether they use the whole range rather
// than video's narrower one; and whether each is sixteen bits with ten used, the highest, rather
// than eight.
struct Samples {
  uint8_t matrix = 1;
  bool fullRange = false;
  bool tenBits = false;

  bool operator==(const Samples &) const = default;
};

// Makes `width` by `height` samples into opaque 0xFFRRGGBB pixels, `pixelStride` bytes a row: luma
// `lumaStride` bytes a row, and chroma at half the width and height, rounded up, blue and red
// interleaved, `chromaStride` bytes a row. Each pixel is its own luma sample with the chroma of the
// two by two it lies in, rounded to the nearest color; colors outside the range clip.
inline void convertSamples(const Samples &samples, const uint8_t *luma, uint32_t lumaStride,
                           const uint8_t *chroma, uint32_t chromaStride, uint32_t width,
                           uint32_t height, uint32_t *pixels, uint32_t pixelStride) {
  // ITU-T H.273's numbers, in fixed point with 16 fractional bits, from samples of 8 or 10 bits.
  double kr = 0.2126, kb = 0.0722;
  if (samples.matrix == 0) {
    kr = 0.299;
    kb = 0.114;
  } else if (samples.matrix == 2) {
    kr = 0.2627;
    kb = 0.0593;
  }
  auto kg = 1 - kr - kb;
  auto extra = samples.tenBits ? 2 : 0;
  auto most = (256 << extra) - 1;
  auto lumaScale = 255.0 / (samples.fullRange ? most : 219 << extra);
  auto chromaScale = 255.0 / (samples.fullRange ? most : 224 << extra);
  auto fixed = [](double value) { return static_cast<int32_t>(std::lround(value * 65536)); };
  auto scale = fixed(lumaScale);
  auto offset = samples.fullRange ? 0 : 16 << extra;
  auto center = 128 << extra;
  auto redCr = fixed(2 * (1 - kr) * chromaScale);
  auto blueCb = fixed(2 * (1 - kb) * chromaScale);
  auto greenCb = fixed(2 * (1 - kb) * kb / kg * chromaScale);
  auto greenCr = fixed(2 * (1 - kr) * kr / kg * chromaScale);
  auto channel = [](int32_t value) {
    return static_cast<uint32_t>(std::clamp((value + 0x8000) >> 16, 0, 255));
  };
  // A sample at `index` of a row: the ten highest bits of a sixteen-bit one, little-endian.
  auto at = [&samples](const uint8_t *row, uint32_t index) -> int32_t {
    if (samples.tenBits) {
      return (row[index * 2 + 1] << 2) | (row[index * 2] >> 6);
    }
    return row[index];
  };

  for (uint32_t y = 0; y < height; ++y) {
    const auto *lumaRow = luma + static_cast<size_t>(y) * lumaStride;
    const auto *chromaRow = chroma + static_cast<size_t>(y / 2) * chromaStride;
    auto *row =
        reinterpret_cast<uint32_t *>(reinterpret_cast<uint8_t *>(pixels) + y * size_t{pixelStride});
    for (uint32_t x = 0; x < width; ++x) {
      int32_t value = (at(lumaRow, x) - offset) * scale;
      auto blue = at(chromaRow, (x / 2) * 2) - center;
      auto red = at(chromaRow, (x / 2) * 2 + 1) - center;
      row[x] = 0xff000000u | (channel(value + redCr * red) << 16) |
               (channel(value - greenCb * blue - greenCr * red) << 8) |
               channel(value + blueCb * blue);
    }
  }
}

// The bytes a row of a plane takes at its narrowest: luma's `width` samples, or chroma's half as
// many pairs, rounded up.
inline uint32_t lumaRowBytes(const Samples &samples, uint32_t width) {
  return width * (samples.tenBits ? 2u : 1u);
}
inline uint32_t chromaRowBytes(const Samples &samples, uint32_t width) {
  return (width + 1) / 2 * 2 * (samples.tenBits ? 2u : 1u);
}
inline uint32_t chromaRows(uint32_t height) { return (height + 1) / 2; }
} // namespace desktop::compositor

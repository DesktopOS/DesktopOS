/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Camera pictures
 *   Desktop Camera Application
 **********************************************************/
#pragma once
#include "format.h"
#include <cstdint>
#include <span>
#include <vector>

// What a camera sends as something to show or to keep. See drivers/camera.md#pictures-for-people.
namespace desktop::camera {

// A plane of luma and one of 4:2:0 chroma, the blue difference first, as a window's buffer of video
// samples has them (window::Planes). The size is even.
struct Planes {
  uint8_t *luma = nullptr;
  uint32_t lumaStride = 0;
  uint8_t *chroma = nullptr;
  uint32_t chromaStride = 0;
};

// Writes the picture `bytes` hold in `format` to `planes`, its left and right exchanged if
// `mirrored`, as a mirror shows it. The matrix and range stay the format's. False for a picture
// that is not whole.
bool draw(const Format &format, std::span<const uint8_t> bytes, const Planes &planes,
          bool mirrored);

// The picture as a JPEG file, or empty for one that is not whole. One the camera sent as JPEG keeps
// every value it has, and gains the Huffman tables many cameras leave out.
std::vector<uint8_t> encode(const Format &format, std::span<const uint8_t> bytes);
} // namespace desktop::camera

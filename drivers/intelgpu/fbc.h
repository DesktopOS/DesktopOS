/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel frame buffer compression's buffer
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <algorithm>
#include <cstdint>
#include <optional>

// The compressed frame buffer (CFB) frame buffer compression (FBC) keeps in stolen memory for a
// plane of 32-bit pixels, as Linux's intel_fbc.c sizes it on display 30. Arithmetic only, so
// display_test.cpp checks it on the build machine. See drivers/intelgpu/README.md.
namespace desktop::intel_gpu::fbc {

// The most lines the CFB covers on display 7 and later; lines past them are not compressed.
inline constexpr uint32_t kMostLines = 2560;

// The CFB's stride in bytes at 1:1 for a plane `width` pixels wide whose lines are `stride` bytes
// apart (intel_fbc_cfb_stride): the line 512-byte aligned, and no less than a four-line segment
// at 4:1 plus 64 bytes (Wa_16011863758), 512-byte aligned, spread over its lines.
constexpr uint32_t cfbStride(uint32_t width, uint32_t stride) {
  constexpr uint32_t kAlignment = 512;
  constexpr uint32_t kSegmentLines = 4;
  constexpr uint32_t kWorstLimit = 4;
  auto align = [](uint32_t value) { return (value + kAlignment - 1) & ~(kAlignment - 1); };
  auto segment = align(width * 4 * kSegmentLines / kWorstLimit + 64);
  return std::max(align(stride), segment * kWorstLimit / kSegmentLines);
}

struct Layout {
  // How far each line must compress at worst (DPFC_CTL's limit): 1, 2 or 4 to 1.
  uint32_t limit = 0;
  // GLK_FBC_STRIDE's stride, in 64-byte units per four-line segment at the limit, where the CFB's
  // stride is not the plane's; zero where it is.
  uint32_t strideOverride = 0;
  // The CFB's size at the limit.
  uint32_t bytes = 0;
  bool operator==(const Layout &) const = default;
};

// The CFB for a plane `width` by `height` whose lines are `stride` bytes apart, in at most
// `capacity` bytes: at the least limit it fits at (find_compression_limit), or nothing where it
// fits at none.
constexpr std::optional<Layout> layout(uint32_t width, uint32_t height, uint32_t stride,
                                       uint64_t capacity) {
  auto cfb = cfbStride(width, stride);
  auto bytes = uint64_t{std::min(height, kMostLines)} * cfb;
  for (uint32_t limit = 1; limit <= 4; limit *= 2) {
    if (bytes / limit <= capacity) {
      return Layout{.limit = limit,
                    .strideOverride = (cfb != stride) ? cfb * 4 / 64 / limit : 0,
                    .bytes = static_cast<uint32_t>(bytes / limit)};
    }
  }
  return std::nullopt;
}
} // namespace desktop::intel_gpu::fbc

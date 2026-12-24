/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Camera formats
 *   Desktop Camera Application
 **********************************************************/
#pragma once
#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

// A camera's formats as plain values, and which of them to use when nobody chose. Tested on the
// build machine.
namespace desktop::camera {

// CameraEncoding (drivers/camera.capnp).
enum class Encoding : uint8_t { kMjpeg, kYuyv, kNv12, kGray };

struct Format {
  Encoding encoding = Encoding::kMjpeg;
  uint32_t width = 0;
  uint32_t height = 0;
  // In microseconds, shortest first.
  std::vector<uint32_t> intervals;
  bool bt709 = false;
  bool fullRange = false;

  // Pictures a second at most.
  double rate() const {
    return (intervals.empty() || !intervals.front()) ? 0 : 1e6 / intervals.front();
  }
};

inline const char *nameOf(Encoding encoding) {
  switch (encoding) {
  case Encoding::kMjpeg:
    return "Motion JPEG";
  case Encoding::kYuyv:
    return "YUYV";
  case Encoding::kNv12:
    return "NV12";
  case Encoding::kGray:
    return "gray";
  }
  return "";
}

// The slowest that looks like motion rather than a run of pictures.
inline constexpr double kSmooth = 24;

// The format to use for pictures `width` by `height`, or of any size for zeros: the largest the
// camera sends smoothly, or without one, the fastest; and of several alike, one that needs no
// decoding.
inline std::optional<size_t> choose(const std::vector<Format> &formats, uint32_t width = 0,
                                    uint32_t height = 0) {
  std::optional<size_t> best;
  auto rank = [](const Format &format) {
    auto smooth = format.rate() >= kSmooth;
    return std::tuple(smooth, smooth ? 0.0 : format.rate(), uint64_t{format.width} * format.height,
                      std::min(format.rate(), 30.0), format.encoding != Encoding::kMjpeg);
  };
  for (size_t index = 0; index < formats.size(); ++index) {
    const auto &format = formats[index];
    if ((width && (format.width != width)) || (height && (format.height != height))) {
      continue;
    }
    if (!best || (rank(format) > rank(formats[*best]))) {
      best = index;
    }
  }
  return best;
}

struct Size {
  uint32_t width = 0;
  uint32_t height = 0;

  bool operator==(const Size &) const = default;
};

// The sizes the formats come in, largest first, each once.
inline std::vector<Size> sizesOf(const std::vector<Format> &formats) {
  std::vector<Size> sizes;
  for (const auto &format : formats) {
    Size size{format.width, format.height};
    if (std::ranges::find(sizes, size) == sizes.end()) {
      sizes.push_back(size);
    }
  }
  std::ranges::stable_sort(sizes, [](const Size &one, const Size &other) {
    return uint64_t{one.width} * one.height > uint64_t{other.width} * other.height;
  });
  return sizes;
}
} // namespace desktop::camera

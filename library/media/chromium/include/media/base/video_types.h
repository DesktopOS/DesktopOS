// The picture layouts Chromium's decoders report.
#pragma once
#include <cstdint>
#include <ostream>

namespace media {
enum class VideoChromaSampling : uint8_t {
  kUnknown = 0,
  k420, // Chroma at half the width and height.
  k422, // At half the width.
  k444, // At the full size.
  k400, // None: monochrome.
  kMaxValue = k400,
};
inline const char *VideoChromaSamplingToString(VideoChromaSampling sampling) {
  switch (sampling) {
  case VideoChromaSampling::k420:
    return "4:2:0";
  case VideoChromaSampling::k422:
    return "4:2:2";
  case VideoChromaSampling::k444:
    return "4:4:4";
  case VideoChromaSampling::k400:
    return "4:0:0";
  default:
    return "unknown chroma sampling";
  }
}
} // namespace media

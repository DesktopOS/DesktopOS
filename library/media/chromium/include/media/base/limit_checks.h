// Whether a picture's size is within Chromium's limits (media/base/limits.h).
#pragma once
#include <cstdint>
#include <media/base/limits.h>
#include <ui/gfx/geometry/size.h>

namespace media {
constexpr bool ValidMediaSize(const gfx::Size &size) {
  return size.width() <= limits::kMaxDimension && size.height() <= limits::kMaxDimension &&
         size.Area64() <= uint64_t(limits::kMaxCanvas);
}
} // namespace media

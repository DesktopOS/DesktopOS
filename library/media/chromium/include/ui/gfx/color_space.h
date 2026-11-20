// The part of Chromium's gfx::ColorSpace its decoders name: the range a stream's samples use.
#pragma once
#include <cstdint>

namespace gfx {
class ColorSpace {
public:
  enum class RangeID : uint8_t { INVALID, LIMITED, FULL, DERIVED, kMaxValue = DERIVED };
};
} // namespace gfx

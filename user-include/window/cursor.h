#pragma once
#include <cstddef>
#include <cstdint>

namespace desktop::window {
// The largest cursor picture Window.setCursorImage takes: a side, and its pixels' bytes, which
// leaves room for RPC framing inside the channel's maximum message size.
inline constexpr uint32_t kMaximumCursorSide = 256;
inline constexpr size_t kMaximumCursorBytes = 48 * 1024;
} // namespace desktop::window

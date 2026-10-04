#pragma once
#include <cstddef>

namespace desktop::window {
// Leaves room for RPC framing inside the channel's maximum message size.
inline constexpr size_t kMaximumClipboardBytes = 32 * 1024;
} // namespace desktop::window

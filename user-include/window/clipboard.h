#pragma once
#include <cstddef>
#include <string>
#include <string_view>

namespace desktop::window {
// How much data the clipboard's formats together may hold, how many formats there may be, and the
// longest format name, in bytes. Room is left for RPC framing and the names inside the channel's
// maximum message size.
inline constexpr size_t kMaximumClipboardBytes = 32 * 1024;
inline constexpr size_t kMaximumClipboardFormats = 8;
inline constexpr size_t kMaximumClipboardFormat = 255;

// Plain text, in UTF-8: what text fields copy and paste.
inline constexpr std::string_view kClipboardText = "text/plain";

// One form of what the clipboard holds: its format, a MIME type, and its bytes. See
// services/windows.md, Clipboard.
struct ClipboardItem {
  std::string format;
  std::string data;
};
} // namespace desktop::window

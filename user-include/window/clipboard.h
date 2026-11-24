#pragma once
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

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

// A file manager's files, cut or copied, as the clipboard holds them and a drag carries them:
// "cut" or "copy", then each path after a NUL. A window offers only files its program sees, and
// for a cut or a drag that may move them, may change, which the compositor checks as it takes
// them, so a program pasting or dropping them acts only on what their writer could. See
// services/windows.md, Files cut and copied.
inline constexpr std::string_view kClipboardFiles = "application/x-desktop-files";

// Files cut or copied, by path.
struct ClipboardFiles {
  bool cut = false;
  std::vector<std::string> paths;

  bool operator==(const ClipboardFiles &) const = default;
};

// The files kClipboardFiles data names, each path as it is written there, or nothing when it is
// not "cut" or "copy" followed by at least one path.
inline std::optional<ClipboardFiles> parseClipboardFiles(std::string_view data) {
  auto end = data.find('\0');
  auto kind = data.substr(0, end);
  if ((kind != "cut") && (kind != "copy")) {
    return std::nullopt;
  }
  ClipboardFiles result{kind == "cut", {}};
  while (end != std::string_view::npos) {
    auto at = end + 1;
    end = data.find('\0', at);
    result.paths.emplace_back(data.substr(at, end == std::string_view::npos ? end : end - at));
  }
  if (result.paths.empty()) {
    return std::nullopt;
  }
  return result;
}
} // namespace desktop::window

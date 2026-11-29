#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace desktop::window {
// How much data one copy's formats together may hold, how many formats there may be, and the
// longest format name, in bytes. See services/windows.md, Clipboard.
inline constexpr size_t kMaximumClipboardBytes = 64 * 1024 * 1024;
inline constexpr size_t kMaximumClipboardFormats = 16;
inline constexpr size_t kMaximumClipboardFormat = 255;

// Up to how many bytes, the formats together, travel in the message of a write, a read or a drop;
// more go in a pageset. Room is left for RPC framing and the names inside the channel's maximum
// message size.
inline constexpr size_t kInlineClipboardBytes = 32 * 1024;

// Plain text, in UTF-8: what text fields copy and paste.
inline constexpr std::string_view kClipboardText = "text/plain";

// One form of what the clipboard holds: its format, a MIME type, and its bytes. See
// services/windows.md, Clipboard.
struct ClipboardItem {
  std::string format;
  std::string data;
};

// A format the clipboard holds and how many bytes it is.
struct ClipboardFormat {
  std::string format;
  uint64_t size = 0;
};

// What becomes of a copy beside being what the clipboard holds (Window.writeClipboard's `keep`).
enum class ClipboardKeep : uint8_t {
  // It joins the clipboard's history.
  kHistory,
  // It replaces the newest entry of the history, where this program wrote that and the clipboard
  // still holds it, rather than adding another: a kill appended to the last, as Emacs's are.
  kAmend,
  // It joins no history: gone once replaced, as vi's deletions are.
  kCurrent,
  // A secret, such as a password: as kCurrent, and shown nowhere, and cleared when the session
  // locks.
  kSecret,
};

// How a copy is written: what becomes of it, and when the clipboard is cleared if it still holds
// it, in microseconds, or zero for never.
struct ClipboardOptions {
  ClipboardKeep keep = ClipboardKeep::kHistory;
  uint64_t expires = 0;
};

// Whether `format` names a clipboard format: a MIME type without parameters, `type/subtype`, each
// part lower-case letters, digits and RFC 6838's `!#$&-^_.+`, starting with a letter or digit, no
// longer than kMaximumClipboardFormat.
inline bool validClipboardFormat(std::string_view format) {
  if (format.empty() || (format.size() > kMaximumClipboardFormat)) {
    return false;
  }
  auto slash = format.find('/');
  if ((slash == std::string_view::npos) ||
      (format.find('/', slash + 1) != std::string_view::npos)) {
    return false;
  }
  auto part = [](std::string_view text) {
    if (text.empty()) {
      return false;
    }
    for (size_t at = 0; at < text.size(); ++at) {
      auto c = text[at];
      auto alphanumeric = ((c >= 'a') && (c <= 'z')) || ((c >= '0') && (c <= '9'));
      if (!alphanumeric &&
          ((at == 0) || (std::string_view("!#$&-^_.+").find(c) == std::string_view::npos))) {
        return false;
      }
    }
    return true;
  };
  return part(format.substr(0, slash)) && part(format.substr(slash + 1));
}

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

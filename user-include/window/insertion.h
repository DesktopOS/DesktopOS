/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Text inserted into a window without a key
 **********************************************************/
#pragma once
#include <cstddef>
#include <string_view>
#include <text/utf8.h>

namespace desktop::window {
// The most text one Compositor.insertText carries, in bytes.
inline constexpr size_t kMaximumInsertion = 1024;

// Whether `text` can be inserted into a window as though it were typed: UTF-8 with no control
// characters or line breaks, so it presses no key a window acts on, as Enter runs a command in a
// terminal. See services/windows.md, Inserted text.
inline bool insertable(std::string_view text) {
  if (text.empty() || text.size() > kMaximumInsertion || !text::valid(text)) {
    return false;
  }
  for (size_t offset = 0; offset < text.size();) {
    auto character = text::next(text, offset);
    if (character < 0x20 || (character >= 0x7f && character < 0xa0) || character == 0x2028 ||
        character == 0x2029) {
      return false;
    }
  }
  return true;
}
} // namespace desktop::window

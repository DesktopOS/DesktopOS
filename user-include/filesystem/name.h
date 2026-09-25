/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   File name matching
 *   Desktop File System Library
 **********************************************************/
#pragma once
#include <stddef.h>
#include <string_view>

namespace desktop::filesystem {

// ASCII case-insensitive name comparison shared by Loader, VFS and filesystem formats.
// Listings preserve original spelling. Non-ASCII UTF-8 bytes compare unchanged; this is
// not Unicode case folding. Header-only so bootstrap users need no filesystem library.
constexpr char foldName(char character) {
  return ((character >= 'a') && (character <= 'z')) ? static_cast<char>(character - 'a' + 'A')
                                                    : character;
}

constexpr bool sameName(std::string_view left, std::string_view right) {
  // Folding ASCII letters does not change byte length, so different lengths mean different names.
  if (left.size() != right.size()) {
    return false;
  }

  for (size_t index = 0; index < left.size(); ++index) {
    if (foldName(left[index]) != foldName(right[index])) {
      return false;
    }
  }

  return true;
}
} // namespace desktop::filesystem

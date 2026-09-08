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
  // Folding an ASCII letter does not change how many bytes it takes, so a difference in length is a
  // difference in name and there is nothing to compare.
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

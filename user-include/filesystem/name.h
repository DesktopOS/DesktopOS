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

// Whether two names name the same thing.
//
// What a lookup compares with, rather than ==. Names in this system are matched without regard to
// case and reported with the case they were written in, which is what FAT does and what a desktop
// expects -- so "Sectors.txt" and "SECTORS.TXT" are one name, and a listing still shows the one
// that was written.
//
// Here rather than in any one of the six that want it. Two of them carrying their own copy of a
// name-matching rule is how two come to disagree about whether two names are the same, and the
// namespace has to agree with the file systems mounted into it about what a name is.
//
// Header only, so this is a rule rather than a library: the Loader and the namespace reach it
// without linking libfilesystem, and neither has a volume to read.
//
// The folding is ASCII only. Matching the rest of Unicode means a case table -- FAT keeps one
// beside its boot block -- which nothing here writes and nothing here has yet had to read, so a
// name outside ASCII compares byte for byte. UTF-8 is what makes that safe rather than merely
// tolerable: a continuation byte is never a letter this would have folded, so no two distinct names
// can collide through it.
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

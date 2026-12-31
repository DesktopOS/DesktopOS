/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   File name matching
 *   Desktop File System Library
 **********************************************************/
#pragma once
#include <stddef.h>
#include <string_view>
#include <text/casefold.h>
#include <text/utf8.h>

// Case-insensitive name comparison shared by Loader, VFS and filesystem formats: names match when
// their characters do after Unicode simple case folding (text/casefold.h), so "É.txt" and "é.txt"
// are one name. Listings preserve the original spelling. Names are compared as given, without
// normalization. A byte that is not part of well-formed UTF-8, which only a volume written
// elsewhere can hold, matches only itself. Header-only so bootstrap users need no filesystem
// library. See library/text.md.
namespace desktop::filesystem {

// What the character at `offset` compares as, advancing `offset` past it.
constexpr char32_t nextFolded(std::string_view name, size_t &offset) {
  auto byte = static_cast<unsigned char>(name[offset]);
  if (byte < 0x80) {
    ++offset;
    return text::fold(byte);
  }

  char32_t malformed = 0;
  auto character = text::next(name, offset, &malformed);
  return malformed ? malformed : text::fold(character);
}

// Orders names consistently with sameName(): negative, zero or positive as `left` sorts before,
// with or after `right`, by folded character.
constexpr int compareNames(std::string_view left, std::string_view right) {
  size_t leftAt = 0;
  size_t rightAt = 0;
  while (leftAt < left.size() && rightAt < right.size()) {
    auto leftCharacter = nextFolded(left, leftAt);
    auto rightCharacter = nextFolded(right, rightAt);
    if (leftCharacter != rightCharacter) {
      return leftCharacter < rightCharacter ? -1 : 1;
    }
  }

  // Folding can change a character's length in bytes (the Kelvin sign is three, the k it folds to
  // one), so lengths are compared only once one name runs out.
  return static_cast<int>(leftAt < left.size()) - static_cast<int>(rightAt < right.size());
}

constexpr bool sameName(std::string_view left, std::string_view right) {
  return compareNames(left, right) == 0;
}

// Whether `name` begins with `sought`, or holds it anywhere, by folded character: what finding a
// name by typing part of it looks for.
constexpr bool nameBegins(std::string_view name, std::string_view sought) {
  size_t nameAt = 0;
  size_t soughtAt = 0;
  while (soughtAt < sought.size()) {
    if (nameAt >= name.size() || nextFolded(name, nameAt) != nextFolded(sought, soughtAt)) {
      return false;
    }
  }
  return true;
}

constexpr bool nameHolds(std::string_view name, std::string_view sought) {
  for (size_t at = 0; at < name.size(); (void)nextFolded(name, at)) {
    if (nameBegins(name.substr(at), sought)) {
      return true;
    }
  }
  return sought.empty();
}

// The longest symbolic link target in bytes: POSIX's PATH_MAX, less the terminator readlink() does
// not write. Directory.createLink refuses a longer one, so a format storing links can store any
// target a caller may make.
constexpr size_t kMaximumLinkLength = 4095;

// Whether a link target is of a length Directory.createLink accepts and holds no terminator.
// Whether it is UTF-8 is a separate question, answered with its own error.
constexpr bool linkTargetFits(std::string_view target) {
  return !target.empty() && (target.size() <= kMaximumLinkLength) &&
         (target.find('\0') == std::string_view::npos);
}
} // namespace desktop::filesystem

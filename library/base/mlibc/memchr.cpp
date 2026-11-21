/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   memchr over llvm-libc's search a vector at a time
 *   Desktop Base Library
 **********************************************************/
#include "src/string/string_utils.h"

// llvm-libc's memchr, with its search a vector at a time (LIBC_COPT_FIND_FIRST_CHARACTER_IMPL), may
// answer with the byte just past the `size` asked about: its vector searches test the match's
// offset against the bytes left with < where <= is out of range. So a match that far, and any match
// in no bytes at all, is taken as none. See library/README.md#the-c-library.
extern "C" [[gnu::visibility("default")]] void *memchr(const void *source, int value, size_t size) {
  if (size == 0) {
    return nullptr;
  }
  const auto *bytes = static_cast<const unsigned char *>(source);
  auto *found = static_cast<unsigned char *>(LIBC_NAMESPACE::internal::find_first_character(
      bytes, static_cast<unsigned char>(value), size));
  if (!found || static_cast<size_t>(found - bytes) >= size) {
    return nullptr;
  }
  return found;
}

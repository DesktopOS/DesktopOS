/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Reading UTF-8
 *   Desktop Font Library
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>
#include <string_view>

// Header only, so it is a rule rather than a library, the way <filesystem/name.h> is: what a
// sequence of bytes means is arithmetic, and the two callers reach it without linking anything.
namespace desktop::font {

// What a byte that begins no valid sequence is drawn as. U+FFFD, which every font that covers Latin
// has, and which shows as a marked box rather than as nothing -- a byte nobody expected takes a
// column and is visible as a gap instead of vanishing. That rule is older than this file; it is
// what the bitmap tables did by clamping to a space.
inline constexpr char32_t kReplacement = 0xfffd;

// The next codepoint in `text`, advancing `offset` past the bytes it took.
//
// A malformed sequence consumes exactly one byte and yields the replacement. Consuming one rather
// than the length the lead byte claimed is what stops a truncated sequence at the end of a string
// from swallowing whatever follows it, and it is what lets a decoder resynchronise on the next
// lead byte instead of on the next valid string.
constexpr char32_t next(std::string_view text, size_t &offset) {
  auto byte = [&](size_t at) { return static_cast<uint8_t>(text[at]); };

  if (offset >= text.size()) {
    return kReplacement;
  }

  auto lead = byte(offset);
  auto start = offset;
  ++offset;

  if (lead < 0x80) {
    return lead;
  }

  // How many continuation bytes the lead promises, and the bits it contributes itself.
  uint32_t following = 0;
  char32_t value = 0;
  if ((lead & 0xe0) == 0xc0) {
    following = 1;
    value = lead & 0x1f;
  } else if ((lead & 0xf0) == 0xe0) {
    following = 2;
    value = lead & 0x0f;
  } else if ((lead & 0xf8) == 0xf0) {
    following = 3;
    value = lead & 0x07;
  } else {
    return kReplacement;
  }

  if (start + following >= text.size()) {
    return kReplacement;
  }

  for (uint32_t index = 1; index <= following; ++index) {
    auto continuation = byte(start + index);
    if ((continuation & 0xc0) != 0x80) {
      return kReplacement;
    }
    value = (value << 6) | (continuation & 0x3f);
  }

  // An overlong sequence encodes a small value in more bytes than it needs, and two encodings of
  // one character is one more than anything above should have to compare. The surrogate range is
  // not a character at all, and anything past U+10FFFF is not one either.
  static constexpr char32_t kSmallest[] = {0, 0x80, 0x800, 0x10000};
  if (value < kSmallest[following] || (value >= 0xd800 && value <= 0xdfff) || value > 0x10ffff) {
    return kReplacement;
  }

  offset = start + following + 1;
  return value;
}

// How many codepoints `text` holds, counting a malformed byte as one.
constexpr size_t count(std::string_view text) {
  size_t found = 0;
  for (size_t offset = 0; offset < text.size(); ++found) {
    next(text, offset);
  }
  return found;
}
} // namespace desktop::font

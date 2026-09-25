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

// Header-only, like <filesystem/name.h>: decoding bytes is pure arithmetic, and callers need not
// link anything.
namespace desktop::font {

// What a byte that starts no valid sequence is drawn as: U+FFFD, which every font covering Latin
// has. It shows as a marked box, so an unexpected byte takes a visible column instead of vanishing.
inline constexpr char32_t kReplacement = 0xfffd;

// The next codepoint in `text`, advancing `offset` past it.
//
// A malformed sequence consumes exactly one byte and yields the replacement. Consuming one byte
// rather than the length the lead byte claims keeps a truncated sequence at the end of a string
// from swallowing what follows, and lets decoding resynchronize at the next lead byte.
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

  // Continuation bytes the lead byte promises, and the bits it contributes.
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

  // Rejected: overlong encodings (a small value in more bytes than needed, giving two encodings for
  // one character), the surrogate range (not characters), and anything above U+10FFFF.
  static constexpr char32_t kSmallest[] = {0, 0x80, 0x800, 0x10000};
  if (value < kSmallest[following] || (value >= 0xd800 && value <= 0xdfff) || value > 0x10ffff) {
    return kReplacement;
  }

  offset = start + following + 1;
  return value;
}

// The number of codepoints in `text`, counting each malformed byte as one.
constexpr size_t count(std::string_view text) {
  size_t found = 0;
  for (size_t offset = 0; offset < text.size(); ++found) {
    next(text, offset);
  }
  return found;
}
} // namespace desktop::font

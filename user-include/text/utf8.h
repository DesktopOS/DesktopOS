/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Reading and writing UTF-8
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

// Header-only, like <filesystem/name.h>, which uses it: decoding bytes is pure arithmetic, and
// callers need not link anything. UTF-8 is the system's one text encoding; see library/text.md.
namespace desktop::text {

// What a byte that starts no valid sequence decodes to: U+FFFD, which every font covering Latin
// has. It shows as a marked box, so an unexpected byte takes a visible column instead of vanishing.
inline constexpr char32_t kReplacement = 0xfffd;

// What next() reports for a malformed sequence through `malformed`: the byte it consumed, offset
// past every character, so different bytes stay different when compared.
inline constexpr char32_t kFirstMalformed = 0x110000;

// The next character in `text`, advancing `offset` past it. A malformed sequence consumes exactly
// one byte and yields kReplacement, or kFirstMalformed plus the byte through `malformed`.
//
// Consuming one byte rather than the length the lead byte claims keeps a truncated sequence at the
// end of a string from swallowing what follows, and lets decoding resynchronize at the next lead
// byte.
constexpr char32_t next(std::string_view text, size_t &offset, char32_t *malformed = nullptr) {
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

  auto fail = [&]() {
    if (malformed) {
      *malformed = kFirstMalformed + lead;
    }
    return kReplacement;
  };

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
    return fail();
  }

  if (start + following >= text.size()) {
    return fail();
  }

  for (uint32_t index = 1; index <= following; ++index) {
    auto continuation = byte(start + index);
    if ((continuation & 0xc0) != 0x80) {
      return fail();
    }
    value = (value << 6) | (continuation & 0x3f);
  }

  // Rejected: overlong encodings (a small value in more bytes than needed, giving two encodings for
  // one character), the surrogate range (not characters), and anything above U+10FFFF.
  static constexpr char32_t kSmallest[] = {0, 0x80, 0x800, 0x10000};
  if (value < kSmallest[following] || (value >= 0xd800 && value <= 0xdfff) || value > 0x10ffff) {
    return fail();
  }

  offset = start + following + 1;
  return value;
}

// The number of characters in `text`, counting each malformed byte as one.
constexpr size_t count(std::string_view text) {
  size_t found = 0;
  for (size_t offset = 0; offset < text.size(); ++found) {
    next(text, offset);
  }
  return found;
}

// Whether `text` is well-formed UTF-8 throughout.
constexpr bool valid(std::string_view text) {
  for (size_t offset = 0; offset < text.size();) {
    char32_t malformed = 0;
    next(text, offset, &malformed);
    if (malformed) {
      return false;
    }
  }
  return true;
}

// Appends `character` to `into` as UTF-8. A surrogate or a value above U+10FFFF, which UTF-8
// cannot carry, is written as kReplacement.
inline void append(std::string &into, char32_t character) {
  if ((character >= 0xd800 && character <= 0xdfff) || character > 0x10ffff) {
    character = kReplacement;
  }
  if (character < 0x80) {
    into.push_back(static_cast<char>(character));
  } else if (character < 0x800) {
    into.push_back(static_cast<char>(0xc0 | (character >> 6)));
    into.push_back(static_cast<char>(0x80 | (character & 0x3f)));
  } else if (character < 0x10000) {
    into.push_back(static_cast<char>(0xe0 | (character >> 12)));
    into.push_back(static_cast<char>(0x80 | ((character >> 6) & 0x3f)));
    into.push_back(static_cast<char>(0x80 | (character & 0x3f)));
  } else {
    into.push_back(static_cast<char>(0xf0 | (character >> 18)));
    into.push_back(static_cast<char>(0x80 | ((character >> 12) & 0x3f)));
    into.push_back(static_cast<char>(0x80 | ((character >> 6) & 0x3f)));
    into.push_back(static_cast<char>(0x80 | (character & 0x3f)));
  }
}
} // namespace desktop::text

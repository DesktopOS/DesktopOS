/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What a block device calls itself
 *   Desktop Block Driver Library
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

namespace desktop::block {

// A name as a device gives it, an ASCII field padded with spaces or zeroes, as Block.info's
// `model`: printable, without the padding. The bytes are the device's, so any that are not
// printable ASCII become question marks.
inline std::string modelText(const uint8_t *at, size_t length) {
  std::string text;
  for (size_t index = 0; index < length; ++index) {
    auto character = static_cast<char>(at[index]);
    if (!character) {
      break;
    }
    text.push_back(((character >= 0x20) && (character <= 0x7e)) ? character : '?');
  }
  auto first = text.find_first_not_of(' ');
  if (first == std::string::npos) {
    return {};
  }
  return text.substr(first, text.find_last_not_of(' ') - first + 1);
}
} // namespace desktop::block

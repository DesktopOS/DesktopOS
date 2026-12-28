/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Command lines without a shell
 *   Desktop Open Library
 **********************************************************/
#pragma once
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace desktop::open {

// Splits a command into words as the launcher's Run row and a remote client's `run` do: by spaces,
// with double quotes keeping spaces in a word and a backslash taking the next character as it is,
// and nothing else expanded. An unclosed quote runs to the end.
inline std::vector<std::string> splitCommand(std::string_view text) {
  std::vector<std::string> words;
  std::string word;
  bool inWord = false, quoted = false;
  for (size_t index = 0; index < text.size(); ++index) {
    auto character = text[index];
    if (character == '\\' && index + 1 < text.size()) {
      word += text[++index];
      inWord = true;
    } else if (character == '"') {
      quoted = !quoted;
      inWord = true;
    } else if ((character == ' ' || character == '\t') && !quoted) {
      if (inWord) {
        words.push_back(std::move(word));
        word.clear();
        inWord = false;
      }
    } else {
      word += character;
      inWord = true;
    }
  }
  if (inWord) {
    words.push_back(std::move(word));
  }
  return words;
}

} // namespace desktop::open

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   show: keys from a terminal
 *   Desktop Automation Utility
 **********************************************************/
#include "keys.h"

#include <cstddef>
#include <optional>
#include <text/utf8.h>

namespace desktop::show {
namespace {

using Kind = Key::Kind;

constexpr std::string_view kPasteEnd = "\033[201~";

// The longest sequence read, past which what began it is dropped.
constexpr size_t kLongest = 32;

// What a sequence's last letter, or its number before a tilde, stands for. Modifiers are ignored.
std::optional<Kind> lettered(char letter) {
  switch (letter) {
  case 'A':
    return Kind::Up;
  case 'B':
    return Kind::Down;
  case 'C':
    return Kind::Right;
  case 'D':
    return Kind::Left;
  case 'F':
    return Kind::End;
  case 'H':
    return Kind::Home;
  case 'Z':
    return Kind::BackTab;
  default:
    return std::nullopt;
  }
}
std::optional<Kind> numbered(std::string_view number) {
  if (number == "1" || number == "7") {
    return Kind::Home;
  }
  if (number == "3") {
    return Kind::Delete;
  }
  if (number == "4" || number == "8") {
    return Kind::End;
  }
  if (number == "5") {
    return Kind::PageUp;
  }
  if (number == "6") {
    return Kind::PageDown;
  }
  return std::nullopt;
}

// How many bytes a character takes by its first, 1 for one that begins none.
size_t lengthOf(char lead) {
  auto byte = static_cast<uint8_t>(lead);
  return byte >= 0xf0 ? 4 : byte >= 0xe0 ? 3 : byte >= 0xc0 ? 2 : 1;
}
} // namespace

std::vector<Key> KeyReader::read(std::string_view bytes) {
  held_ += bytes;
  std::vector<Key> keys;
  size_t at = 0;
  while (at < held_.size()) {
    std::string_view rest = std::string_view(held_).substr(at);
    if (pasting_) {
      auto end = rest.find(kPasteEnd);
      if (end == rest.npos) {
        break;
      }
      keys.push_back({Kind::Paste, std::string(rest.substr(0, end))});
      pasting_ = false;
      at += end + kPasteEnd.size();
      continue;
    }
    auto byte = static_cast<uint8_t>(rest.front());
    if (byte == 0x1b) {
      if (rest.size() == 1) {
        break;
      }
      if (rest[1] == '\033') {
        keys.push_back({Kind::Escape, {}});
        at += 1;
        continue;
      }
      if (rest[1] != '[' && rest[1] != 'O') {
        // Alt with a key, which nothing here is bound to.
        auto length = 1 + lengthOf(rest[1]);
        if (rest.size() < length) {
          break;
        }
        at += length;
        continue;
      }
      auto end = rest.find_first_not_of("0123456789;:<=>? ", 2);
      if (end == rest.npos) {
        if (rest.size() < kLongest) {
          break;
        }
        at += rest.size();
        continue;
      }
      auto numbers = rest.substr(2, end - 2);
      if (rest[end] == '~' && numbers == "200") {
        pasting_ = true;
      } else if (auto kind = rest[end] == '~' ? numbered(numbers.substr(0, numbers.find(';')))
                                              : lettered(rest[end])) {
        keys.push_back({*kind, {}});
      }
      at += end + 1;
      continue;
    }
    if (byte == '\r' || byte == '\n') {
      keys.push_back({Kind::Enter, {}});
      ++at;
      continue;
    }
    if (byte == '\t') {
      keys.push_back({Kind::Tab, {}});
      ++at;
      continue;
    }
    if (byte == 0x7f || byte == 0x08) {
      keys.push_back({Kind::Backspace, {}});
      ++at;
      continue;
    }
    if (byte < 0x20) {
      keys.push_back({Kind::Control, std::string(1, static_cast<char>(byte + 0x60))});
      ++at;
      continue;
    }
    auto length = lengthOf(rest.front());
    if (rest.size() < length) {
      break;
    }
    auto character = rest.substr(0, length);
    if (text::valid(character)) {
      keys.push_back({Kind::Text, std::string(character)});
      at += length;
    } else {
      ++at;
    }
  }
  held_.erase(0, at);
  return keys;
}

std::vector<Key> KeyReader::expire() {
  auto escape = held_ == "\033";
  if (waiting()) {
    held_.clear();
  }
  return escape ? std::vector<Key>{{Kind::Escape, {}}} : std::vector<Key>{};
}
} // namespace desktop::show

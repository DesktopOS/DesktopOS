/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   show: keys from a terminal
 *   Desktop Automation Utility
 **********************************************************/
#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace desktop::show {

// What a terminal sent: a key, or text pasted. `text` is the character a Text key typed, the letter
// pressed with Control, or what a Paste holds.
struct Key {
  enum class Kind : uint8_t {
    Text,
    Control,
    Paste,
    Enter,
    Tab,
    BackTab,
    Escape,
    Backspace,
    Delete,
    Up,
    Down,
    Left,
    Right,
    Home,
    End,
    PageUp,
    PageDown,
  };
  Kind kind = Kind::Text;
  std::string text;
  bool operator==(const Key &) const = default;
};

// Reads keys from what a terminal sends, over however many reads they come in.
class KeyReader {
public:
  std::vector<Key> read(std::string_view bytes);

  // Whether an Escape may be the beginning of a longer sequence, and the key it is when nothing
  // follows it.
  bool waiting() const { return !pasting_ && !held_.empty() && held_.front() == '\033'; }
  std::vector<Key> expire();

private:
  std::string held_;
  bool pasting_ = false;
};
} // namespace desktop::show

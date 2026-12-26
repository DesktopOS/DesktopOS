/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Terminal keys
 *   Desktop Core Program
 **********************************************************/
#include "keys.h"

#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>

namespace desktop::terminal {
namespace {
// The character Control produces: the letter or punctuation between @ and _, with the two bits that
// make it printable cleared.
char controlled(char character) {
  if (character == '?') {
    return 0x7f;
  }

  auto upper = ((character >= 'a') && (character <= 'z')) ? static_cast<char>(character - 'a' + 'A')
                                                          : character;
  if ((character == ' ') || ((upper >= '@') && (upper <= '_'))) {
    return static_cast<char>(upper & 0x1f);
  }

  return character;
}

// The sequences in services/terminal.md, the same ones the screen interprets for output.
const char *sequenceFor(::Key key) {
  switch (key) {
  case ::Key::ESCAPE:
    return "\33";
  case ::Key::UP:
    return "\33[A";
  case ::Key::DOWN:
    return "\33[B";
  case ::Key::RIGHT:
    return "\33[C";
  case ::Key::LEFT:
    return "\33[D";
  case ::Key::HOME:
    return "\33[H";
  case ::Key::END:
    return "\33[F";
  case ::Key::INSERT:
    return "\33[2~";
  case ::Key::DELETE:
    return "\33[3~";
  case ::Key::PAGE_UP:
    return "\33[5~";
  case ::Key::PAGE_DOWN:
    return "\33[6~";
  // Function keys as xterm sends them.
  case ::Key::F1:
    return "\33OP";
  case ::Key::F2:
    return "\33OQ";
  case ::Key::F3:
    return "\33OR";
  case ::Key::F4:
    return "\33OS";
  case ::Key::F5:
    return "\33[15~";
  case ::Key::F6:
    return "\33[17~";
  case ::Key::F7:
    return "\33[18~";
  case ::Key::F8:
    return "\33[19~";
  case ::Key::F9:
    return "\33[20~";
  case ::Key::F10:
    return "\33[21~";
  case ::Key::F11:
    return "\33[23~";
  case ::Key::F12:
    return "\33[24~";
  default:
    return nullptr;
  }
}
} // namespace

// A cursor key's sequence with the modifiers held, as xterm reports them: CSI 1 ; m and the key's
// final letter, where m is one more than Shift (1), Alt (2) and Control (4) added together. So
// Alt-Left is CSI 1 ; 3 D and Control-Left CSI 1 ; 5 D, which line editors take as a word left. So
// Alt-Delete is CSI 3 ; 3 ~ and Control-Delete CSI 3 ; 5 ~, which delete one. Other sequences, and
// keys pressed alone, are sent as they are.
std::string Keys::modified(const char *sequence) const {
  std::string_view plain(sequence);
  auto modifiers = (shifted() ? 1 : 0) + (alt() ? 2 : 0) + (control() ? 4 : 0);
  if (plain == "\33[3~" && !shifted() && alt() != control()) {
    return "\33[3;" + std::to_string(1 + modifiers) + "~";
  }
  if ((plain.size() != 3) || !plain.starts_with("\33[")) {
    return std::string(plain);
  }
  if (!modifiers) {
    return applicationCursor_ ? std::string("\33O") + plain.back() : std::string(plain);
  }
  return "\33[1;" + std::to_string(1 + modifiers) + plain.back();
}

std::string Keys::arrows(bool up, uint32_t count) const {
  std::string bytes;
  for (uint32_t index = 0; index < count; ++index) {
    bytes += applicationCursor_ ? "\33O" : "\33[";
    bytes += up ? 'A' : 'B';
  }
  return bytes;
}

std::string Keys::paste(std::string_view text, bool bracketed, size_t lineLimit) {
  // Lines as Enter would end them. A CRLF pair is one break.
  std::string bytes;
  size_t line = 0;
  for (size_t index = 0; index < text.size(); ++index) {
    auto value = static_cast<unsigned char>(text[index]);
    if (value == '\r' || value == '\n') {
      if (value == '\r' && index + 1 < text.size() && text[index + 1] == '\n') {
        ++index;
      }
      bytes += '\r';
      line = bytes.size();
    } else if (value == '\t' || (value >= 0x20 && value != 0x7f)) {
      if (lineLimit && (bytes.size() - line + 1 >= lineLimit)) {
        bytes.resize(line);
        break;
      }
      bytes += static_cast<char>(value);
    }
  }

  viewCommand_ = bytes.empty() ? ViewCommand::kNone : ViewCommand::kLive;
  if (bracketed && !bytes.empty()) {
    bytes = "\33[200~" + bytes + "\33[201~";
  }
  return bytes;
}

std::string shellQuoted(std::string_view text) {
  // Not starting with ~ or =, which zsh expands at the start of a word.
  auto plain = !text.empty() && (text.front() != '~') && (text.front() != '=') &&
               std::ranges::all_of(text, [](char character) {
                 auto value = static_cast<unsigned char>(character);
                 return (value >= 0x80) || std::isalnum(value) ||
                        (std::string_view("/._-+,:@%=~").find(character) != std::string_view::npos);
               });
  if (plain) {
    return std::string(text);
  }
  auto control = std::ranges::any_of(text, [](char character) {
    auto value = static_cast<unsigned char>(character);
    return (value < 0x20) || (value == 0x7f);
  });
  if (!control) {
    std::string quoted = "'";
    for (auto character : text) {
      quoted += (character == '\'') ? std::string("'\\''") : std::string(1, character);
    }
    return quoted + "'";
  }
  constexpr char kHex[] = "0123456789abcdef";
  std::string quoted = "$'";
  for (auto character : text) {
    auto value = static_cast<unsigned char>(character);
    if ((value < 0x20) || (value == 0x7f)) {
      quoted += "\\x";
      quoted += kHex[value >> 4];
      quoted += kHex[value & 0xf];
    } else if ((character == '\\') || (character == '\'')) {
      quoted += '\\';
      quoted += character;
    } else {
      quoted += character;
    }
  }
  return quoted + "'";
}

void Keys::resetKeys() {
  leftShift_ = rightShift_ = false;
  leftControl_ = rightControl_ = false;
  leftAlt_ = rightAlt_ = false;
  viewCommand_ = ViewCommand::kNone;
}

std::string Keys::accept(::Key key, ::KeyAction action, std::string_view text) {
  viewCommand_ = ViewCommand::kNone;
  if (key == ::Key::KP_ENTER) {
    key = ::Key::ENTER;
  }
  auto held = action != ::KeyAction::RELEASE;
  switch (key) {
  case ::Key::LEFT_SHIFT:
    leftShift_ = held;
    return {};
  case ::Key::RIGHT_SHIFT:
    rightShift_ = held;
    return {};
  case ::Key::LEFT_CONTROL:
    leftControl_ = held;
    return {};
  case ::Key::RIGHT_CONTROL:
    rightControl_ = held;
    return {};
  case ::Key::LEFT_ALT:
    leftAlt_ = held;
    return {};
  case ::Key::RIGHT_ALT:
    rightAlt_ = held;
    return {};
  default:
    break;
  }

  if (action == ::KeyAction::RELEASE) {
    return {};
  }

  if (shifted() && !control() && !alt()) {
    switch (key) {
    case ::Key::PAGE_UP:
      viewCommand_ = ViewCommand::kPageUp;
      return {};
    case ::Key::PAGE_DOWN:
      viewCommand_ = ViewCommand::kPageDown;
      return {};
    case ::Key::HOME:
      viewCommand_ = ViewCommand::kOldest;
      return {};
    case ::Key::END:
      viewCommand_ = ViewCommand::kLive;
      return {};
    default:
      break;
    }
  }

  std::string bytes;
  if (const auto *sequence = sequenceFor(key)) {
    bytes = modified(sequence);
  } else if (key == ::Key::ENTER) {
    bytes = "\r";
  } else if (key == ::Key::BACKSPACE) {
    bytes = alt() ? "\33\177" : "\177"; // Alt prefixes Escape, as below.
  } else if (key == ::Key::TAB && shifted() && !control() && !alt()) {
    bytes = "\33[Z";
  } else {
    // Tab's meaning is not text, so the keymap gives none, but a terminal sends it as a character.
    std::string typing = (key == ::Key::TAB) ? std::string("\t") : std::string(text);
    if (typing.empty()) {
      return {};
    }

    // Alt prefixes Escape, and Control turns a single ASCII character into its control byte.
    if (alt()) {
      bytes = "\33";
    }
    if (control() && typing.size() == 1) {
      bytes.push_back(controlled(typing[0]));
    } else {
      bytes += typing;
    }
  }

  viewCommand_ = ViewCommand::kLive;
  return bytes;
}
} // namespace desktop::terminal

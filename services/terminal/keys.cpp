/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Terminal keys
 *   Desktop Core Program
 **********************************************************/
#include "keys.h"
#include "escape.h"

#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>
#include <text/utf8.h>
#include <window/keymap.h>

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

namespace {
// A key as the protocol numbers it, and what ends its sequence: a letter or `~` for those xterm has
// a sequence for, and `u` for the rest. Zero for a key it has none for.
struct Numbered {
  unsigned number = 0;
  char final = 'u';
};

// The character a key types, which is its number, or that it types with Shift.
unsigned characterOf(::Key key, bool shifted) {
  window::Keymap keymap;
  auto press = static_cast<uint8_t>(::KeyAction::PRESS);
  if (shifted) {
    (void)keymap.key(static_cast<uint16_t>(::Key::LEFT_SHIFT), press);
  }
  auto text = keymap.key(static_cast<uint16_t>(key), press);
  return text.size() == 1 ? static_cast<unsigned char>(text.front()) : 0;
}

Numbered numberOf(::Key key) {
  auto from = [key](::Key first, unsigned number) {
    return Numbered{number + static_cast<unsigned>(key) - static_cast<unsigned>(first)};
  };
  if (key >= ::Key::F13 && key <= ::Key::F24) {
    return from(::Key::F13, 57376);
  }
  if (key >= ::Key::KP0 && key <= ::Key::KP9) {
    return from(::Key::KP0, 57399);
  }
  switch (key) {
  case ::Key::ESCAPE:
    return {27};
  case ::Key::ENTER:
    return {13};
  case ::Key::TAB:
    return {9};
  case ::Key::BACKSPACE:
    return {127};
  case ::Key::INSERT:
    return {2, '~'};
  case ::Key::DELETE:
    return {3, '~'};
  case ::Key::PAGE_UP:
    return {5, '~'};
  case ::Key::PAGE_DOWN:
    return {6, '~'};
  case ::Key::UP:
    return {1, 'A'};
  case ::Key::DOWN:
    return {1, 'B'};
  case ::Key::RIGHT:
    return {1, 'C'};
  case ::Key::LEFT:
    return {1, 'D'};
  case ::Key::HOME:
    return {1, 'H'};
  case ::Key::END:
    return {1, 'F'};
  case ::Key::F1:
    return {1, 'P'};
  case ::Key::F2:
    return {1, 'Q'};
  // Not a letter, as the answer about the cursor's place ends in F3's.
  case ::Key::F3:
    return {13, '~'};
  case ::Key::F4:
    return {1, 'S'};
  case ::Key::F5:
    return {15, '~'};
  case ::Key::F6:
    return {17, '~'};
  case ::Key::F7:
    return {18, '~'};
  case ::Key::F8:
    return {19, '~'};
  case ::Key::F9:
    return {20, '~'};
  case ::Key::F10:
    return {21, '~'};
  case ::Key::F11:
    return {23, '~'};
  case ::Key::F12:
    return {24, '~'};
  case ::Key::CAPS_LOCK:
    return {57358};
  case ::Key::SCROLL_LOCK:
    return {57359};
  case ::Key::NUM_LOCK:
    return {57360};
  case ::Key::PRINT_SCREEN:
    return {57361};
  case ::Key::PAUSE:
    return {57362};
  case ::Key::MENU:
    return {57363};
  case ::Key::KP_DECIMAL:
    return {57409};
  case ::Key::KP_DIVIDE:
    return {57410};
  case ::Key::KP_MULTIPLY:
    return {57411};
  case ::Key::KP_SUBTRACT:
    return {57412};
  case ::Key::KP_ADD:
    return {57413};
  case ::Key::KP_ENTER:
    return {57414};
  case ::Key::KP_EQUAL:
    return {57415};
  case ::Key::LEFT_SHIFT:
    return {57441};
  case ::Key::LEFT_CONTROL:
    return {57442};
  case ::Key::LEFT_ALT:
    return {57443};
  case ::Key::RIGHT_SHIFT:
    return {57447};
  case ::Key::RIGHT_CONTROL:
    return {57448};
  case ::Key::RIGHT_ALT:
    return {57449};
  default:
    return {characterOf(key, false)};
  }
}

bool isModifier(::Key key) {
  return key == ::Key::LEFT_SHIFT || key == ::Key::RIGHT_SHIFT || key == ::Key::LEFT_CONTROL ||
         key == ::Key::RIGHT_CONTROL || key == ::Key::LEFT_ALT || key == ::Key::RIGHT_ALT;
}
} // namespace

// `ESC [ number : shifted ; modifiers : event ; text` and the final character, with what says
// nothing left out from the end. See https://sw.kovidgoyal.net/kitty/keyboard-protocol/.
std::string Keys::encoded(::Key key, ::KeyAction action, std::string_view text) {
  auto release = action == ::KeyAction::RELEASE;
  if (release && (!told_.erase(key) || !(keyboard_ & kKeyEvents))) {
    return {};
  }
  auto plain = !control() && !alt();
  if (!release && !(keyboard_ & kEveryKey)) {
    // What types text does, and these three do what they always have, so that `reset` can be typed
    // after a program that did not clean up. Modifiers go with other keys.
    if (isModifier(key) || key == ::Key::CAPS_LOCK) {
      return {};
    }
    if (plain && !text.empty()) {
      return std::string(text);
    }
    if (plain && !shifted()) {
      switch (key) {
      case ::Key::ENTER:
        return "\r";
      case ::Key::TAB:
        return "\t";
      case ::Key::BACKSPACE:
        return "\177";
      default:
        break;
      }
    }
  }
  auto [number, final] = numberOf(key);
  if (!number) {
    return {};
  }

  auto first = std::to_string(number);
  if ((keyboard_ & kAlternateKeys) && shifted() && final == 'u') {
    if (auto other = characterOf(key, true); number < 128 && other && other != number) {
      first += ":" + std::to_string(other);
    }
  }
  std::string second;
  auto modifiers = (shifted() ? 1 : 0) + (alt() ? 2 : 0) + (control() ? 4 : 0);
  auto event = !(keyboard_ & kKeyEvents)       ? ""
               : release                       ? ":3"
               : action == ::KeyAction::REPEAT ? ":2"
                                               : "";
  if (modifiers || *event) {
    second = std::to_string(1 + modifiers) + event;
  }
  std::string third;
  if ((keyboard_ & kKeyText) && (keyboard_ & kEveryKey) && plain) {
    for (size_t offset = 0; offset < text.size();) {
      third += (third.empty() ? "" : ":") +
               std::to_string(static_cast<uint32_t>(desktop::text::next(text, offset)));
    }
  }

  if (!release) {
    told_.insert(key);
  }
  std::string bytes = "\33[";
  if (number != 1 || !second.empty()) {
    bytes += first;
  }
  if (!second.empty() || !third.empty()) {
    bytes += ";" + second;
  }
  if (!third.empty()) {
    bytes += ";" + third;
  }
  return bytes + final;
}

std::string Keys::arrows(::Key key, uint32_t count) const {
  std::string bytes;
  for (uint32_t index = 0; index < count; ++index) {
    bytes += applicationCursor_ && !keyboard_ ? "\33O" : "\33[";
    bytes += numberOf(key).final;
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
  told_.clear();
  viewCommand_ = ViewCommand::kNone;
}

std::string Keys::accept(::Key key, ::KeyAction action, std::string_view text) {
  viewCommand_ = ViewCommand::kNone;
  auto held = action != ::KeyAction::RELEASE;
  switch (key) {
  case ::Key::LEFT_SHIFT:
    leftShift_ = held;
    break;
  case ::Key::RIGHT_SHIFT:
    rightShift_ = held;
    break;
  case ::Key::LEFT_CONTROL:
    leftControl_ = held;
    break;
  case ::Key::RIGHT_CONTROL:
    rightControl_ = held;
    break;
  case ::Key::LEFT_ALT:
    leftAlt_ = held;
    break;
  case ::Key::RIGHT_ALT:
    rightAlt_ = held;
    break;
  default:
    break;
  }
  if (isModifier(key) || !held) {
    return keyboard_ ? encoded(key, action, text) : std::string();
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
  if (key == ::Key::KP_ENTER && !keyboard_) {
    key = ::Key::ENTER;
  }
  if (keyboard_) {
    bytes = encoded(key, action, text);
    if (bytes.empty()) {
      return {};
    }
  } else if (const auto *sequence = sequenceFor(key)) {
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

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Terminal input
 *   Desktop Core Program
 **********************************************************/
#include "input.h"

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

// The length of the UTF-8 character `text` ends with, so Backspace removes a character rather than
// a byte of one.
size_t lastCharacter(const std::string &text) {
  size_t length = 0;
  while (length < text.size() && length < 4) {
    ++length;
    if ((static_cast<unsigned char>(text[text.size() - length]) & 0xc0) != 0x80) {
      break;
    }
  }
  return length;
}
} // namespace

std::string Input::typed(::Key key, std::string_view text) const {
  // Tab's meaning is not text, so the keymap gives none, but a terminal sends it as a character.
  if (key == ::Key::TAB) {
    return "\t";
  }
  return std::string(text);
}

// The sequences in services/terminal.md, the same ones the screen interprets for output. Only sent
// in raw mode: the terminal's line editing uses only Backspace and Enter, and keys that need a
// cursor belong to the program that controls it.
const char *Input::sequenceFor(::Key key) {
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

std::string Input::send(std::string bytes) {
  if (bytes.empty() || (queued_ + bytes.size() > kMaximumQueued)) {
    return {};
  }

  queued_ += bytes.size();
  bytes_ += bytes;
  return mode_.echo ? bytes : std::string{};
}

bool Input::insert(std::string_view text) {
  if (text.empty() || (editing_.size() + text.size() >= kMaximumLine) ||
      (queued_ + editing_.size() + text.size() + 1 > kMaximumQueued)) {
    return false;
  }
  editing_ += text;
  return true;
}

bool Input::commit() {
  auto length = editing_.size() + 1;
  if ((length > kMaximumLine) || (queued_ + length > kMaximumQueued)) {
    return false;
  }

  editing_ += '\n';
  queued_ += editing_.size();
  lines_.push_back(std::move(editing_));
  editing_.clear();
  return true;
}

std::string Input::edit(::Key key, const std::string &text) {
  if (key == ::Key::BACKSPACE) {
    if (editing_.empty()) {
      return {};
    }
    editing_.resize(editing_.size() - lastCharacter(editing_));

    // Move back, blank the cell, and move back again. The screen's backspace moves without erasing,
    // like a terminal's, which is what line editors expect.
    return mode_.echo ? "\b \b" : "";
  }

  if (key == ::Key::ENTER) {
    return commit() && mode_.echo ? "\n" : "";
  }

  return insert(text) && mode_.echo ? text : std::string{};
}

std::string Input::paste(std::string_view text, bool bracketed) {
  // Lines as Enter would end them: CR in raw mode, as the keyboard sends, and committed lines in
  // canonical mode. A CRLF pair is one break.
  std::string bytes;
  for (size_t index = 0; index < text.size(); ++index) {
    auto value = static_cast<unsigned char>(text[index]);
    if (value == '\r' || value == '\n') {
      if (value == '\r' && index + 1 < text.size() && text[index + 1] == '\n') {
        ++index;
      }
      bytes += '\r';
    } else if (value == '\t' || (value >= 0x20 && value != 0x7f)) {
      bytes += static_cast<char>(value);
    }
  }

  viewCommand_ = bytes.empty() ? ViewCommand::kNone : ViewCommand::kLive;
  if (bytes.empty()) {
    return {};
  }

  if (!mode_.canonical) {
    if (bracketed) {
      bytes = "\33[200~" + bytes + "\33[201~";
    }
    return send(std::move(bytes));
  }

  // Each line as typed and then Enter, stopping at the first that does not fit.
  std::string echo;
  for (size_t start = 0; start < bytes.size();) {
    auto end = bytes.find('\r', start);
    auto line = std::string_view(bytes).substr(start, end - start);
    if (!line.empty() && !insert(line)) {
      break;
    }
    echo += line;
    if (end == std::string::npos) {
      break;
    }
    if (!commit()) {
      break;
    }
    echo += '\n';
    start = end + 1;
  }
  return mode_.echo ? echo : std::string{};
}

void Input::resetKeys() {
  leftShift_ = rightShift_ = false;
  leftControl_ = rightControl_ = false;
  leftAlt_ = rightAlt_ = false;
  viewCommand_ = ViewCommand::kNone;
}

std::string Input::accept(::Key key, ::KeyAction action, std::string_view text) {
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

  if ((leftShift_ || rightShift_) && !control() && !alt()) {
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

  auto typing = typed(key, text);
  if (!typing.empty() || sequenceFor(key) || key == ::Key::ENTER || key == ::Key::BACKSPACE) {
    viewCommand_ = ViewCommand::kLive;
  }

  // ISIG is deliberately only these terminal semantics, not general signal delivery. The terminal
  // turns this marker into either a read event or a message to the foreground controller.
  if (mode_.signals && control() && (key == ::Key::C)) {
    discard();
    interrupted_ = true;
    return mode_.echo ? "^C\n" : "";
  }

  if (const auto *sequence = sequenceFor(key)) {
    return mode_.canonical ? std::string{} : send(sequence);
  }

  if (mode_.canonical) {
    // EOF is a boundary rather than a byte in canonical mode. A partial line becomes readable
    // without a terminator; an empty marker makes exactly one read answer zero before the terminal
    // resumes waiting for ordinary input.
    if (control() && (key == ::Key::D)) {
      queued_ += editing_.size();
      lines_.push_back(std::move(editing_));
      editing_.clear();
      return {};
    }

    // Control combinations are ignored by the line discipline, since they would be invisible bytes
    // that could not be edited out of the line.
    return control() ? std::string{} : edit(key, typing);
  }

  std::string bytes;
  if (key == ::Key::ENTER) {
    bytes = "\r";
  } else if (key == ::Key::BACKSPACE) {
    bytes = "\177";
  } else {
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

  return send(std::move(bytes));
}

std::string Input::read(size_t count) {
  if (!count) {
    return {};
  }

  if (!mode_.canonical) {
    auto moved = count < bytes_.size() ? count : bytes_.size();
    std::string data(bytes_, 0, moved);
    bytes_.erase(0, moved);
    queued_ -= moved;
    return data;
  }

  if (lines_.empty()) {
    return {};
  }

  auto &line = lines_.front();
  auto left = line.size() - lineOffset_;
  auto moved = count < left ? count : left;
  std::string data(line.data() + lineOffset_, moved);
  lineOffset_ += moved;
  queued_ -= moved;

  if (lineOffset_ == line.size()) {
    lines_.pop_front();
    lineOffset_ = 0;
  }

  return data;
}

std::string Input::drain() {
  std::string pending;
  if (mode_.canonical) {
    for (const auto &line : lines_) {
      pending.append(line, (&line == &lines_.front()) ? lineOffset_ : 0, std::string::npos);
    }
    pending += editing_;
  } else {
    pending = bytes_;
  }

  lines_.clear();
  lineOffset_ = 0;
  editing_.clear();
  bytes_.clear();
  queued_ = 0;
  return pending;
}

void Input::discard() {
  lines_.clear();
  lineOffset_ = 0;
  editing_.clear();
  bytes_.clear();
  queued_ = 0;
}

void Input::fill(const std::string &pending) {
  if (!mode_.canonical) {
    bytes_ = pending.size() > kMaximumQueued ? pending.substr(0, kMaximumQueued) : pending;
    queued_ = bytes_.size();
    return;
  }

  // Either terminator commits a line: a line typed in raw mode ends with the keyboard's carriage
  // return, and one typed in canonical mode with the newline it was translated to.
  for (auto character : pending) {
    if ((character == '\r') || (character == '\n')) {
      editing_ += '\n';
      if (queued_ + editing_.size() > kMaximumQueued) {
        editing_.clear();
        return;
      }
      queued_ += editing_.size();
      lines_.push_back(std::move(editing_));
      editing_.clear();
    } else if (editing_.size() + 1 < kMaximumLine) {
      editing_ += character;
    }
  }
}

void Input::setMode(const Mode &mode) {
  if (mode.canonical == mode_.canonical) {
    mode_ = mode;
    return;
  }

  auto pending = drain();
  mode_ = mode;
  fill(pending);
}
} // namespace desktop::terminal

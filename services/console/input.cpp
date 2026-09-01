/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Console input
 *   Desktop Core Program
 **********************************************************/
#include "input.h"

namespace desktop::console {
namespace {
bool isLetter(::Key key) { return (key >= ::Key::A) && (key <= ::Key::Z); }

// What holding Control makes of a character, which is what the character was always called: the
// letter or the punctuation between @ and _, less the two bits that make it printable.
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
} // namespace

char Input::characterFor(::Key key) const {
  auto shifted = leftShift_ || rightShift_;
  if (isLetter(key)) {
    auto lower =
        static_cast<char>('a' + static_cast<unsigned>(key) - static_cast<unsigned>(::Key::A));
    return shifted != capsLock_ ? static_cast<char>(lower - 'a' + 'A') : lower;
  }

  switch (key) {
  case ::Key::DIGIT0:
    return shifted ? ')' : '0';
  case ::Key::DIGIT1:
    return shifted ? '!' : '1';
  case ::Key::DIGIT2:
    return shifted ? '@' : '2';
  case ::Key::DIGIT3:
    return shifted ? '#' : '3';
  case ::Key::DIGIT4:
    return shifted ? '$' : '4';
  case ::Key::DIGIT5:
    return shifted ? '%' : '5';
  case ::Key::DIGIT6:
    return shifted ? '^' : '6';
  case ::Key::DIGIT7:
    return shifted ? '&' : '7';
  case ::Key::DIGIT8:
    return shifted ? '*' : '8';
  case ::Key::DIGIT9:
    return shifted ? '(' : '9';
  case ::Key::GRAVE:
    return shifted ? '~' : '`';
  case ::Key::MINUS:
    return shifted ? '_' : '-';
  case ::Key::EQUAL:
    return shifted ? '+' : '=';
  case ::Key::LEFT_BRACKET:
    return shifted ? '{' : '[';
  case ::Key::RIGHT_BRACKET:
    return shifted ? '}' : ']';
  case ::Key::BACKSLASH:
    return shifted ? '|' : '\\';
  case ::Key::SEMICOLON:
    return shifted ? ':' : ';';
  case ::Key::APOSTROPHE:
    return shifted ? '"' : '\'';
  case ::Key::COMMA:
    return shifted ? '<' : ',';
  case ::Key::PERIOD:
    return shifted ? '>' : '.';
  case ::Key::SLASH:
    return shifted ? '?' : '/';
  case ::Key::SPACE:
    return ' ';
  case ::Key::TAB:
    return '\t';
  default:
    return 0;
  }
}

// The sequences in services/terminal.md, which are the ones the screen understands going the other
// way. They exist only in raw mode: the console's own line editing is Backspace and Enter, and a
// key that needs a cursor belongs to whoever asked for the cursor.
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

std::string Input::edit(::Key key, char character) {
  if (key == ::Key::BACKSPACE) {
    if (editing_.empty()) {
      return {};
    }
    editing_.pop_back();

    // Move back, blank the cell, and move back again. The screen's backspace moves the cursor and
    // leaves what is there, because that is what a terminal's does and what a line editor needs.
    return mode_.echo ? "\b \b" : "";
  }

  if (key == ::Key::ENTER) {
    auto length = editing_.size() + 1;
    if ((length > kMaximumLine) || (queued_ + length > kMaximumQueued)) {
      return {};
    }

    editing_ += '\n';
    queued_ += editing_.size();
    lines_.push_back(std::move(editing_));
    editing_.clear();
    return mode_.echo ? "\n" : "";
  }

  if (!character || (editing_.size() + 1 >= kMaximumLine) ||
      (queued_ + editing_.size() + 2 > kMaximumQueued)) {
    return {};
  }

  editing_ += character;
  return mode_.echo ? std::string(1, character) : std::string{};
}

std::string Input::accept(::Key key, ::KeyAction action) {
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
  case ::Key::CAPS_LOCK:
    if (action == ::KeyAction::PRESS) {
      capsLock_ = !capsLock_;
    }
    return {};
  default:
    break;
  }

  if (action == ::KeyAction::RELEASE) {
    return {};
  }

  // ISIG is deliberately only these terminal semantics, not general signal delivery. The console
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

    // A key held with Control is one the line discipline has nothing to do with: it would be an
    // invisible byte in the middle of a line nobody could edit back out.
    return control() ? std::string{} : edit(key, characterFor(key));
  }

  std::string bytes;
  if (key == ::Key::ENTER) {
    bytes = "\r";
  } else if (key == ::Key::BACKSPACE) {
    bytes = "\177";
  } else {
    auto character = characterFor(key);
    if (!character) {
      return {};
    }

    if (alt()) {
      bytes = "\33";
    }
    bytes.push_back(control() ? controlled(character) : character);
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

  // Either terminator commits a line, because a line typed in raw mode ended with the carriage
  // return the keyboard sends and one typed in canonical mode ended with the newline this made
  // of it.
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
} // namespace desktop::console

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Canonical console input
 *   Desktop Core Program
 **********************************************************/
#include "input.h"

namespace desktop::console {
namespace {
bool isLetter(::Key key) { return (key >= ::Key::A) && (key <= ::Key::Z); }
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

std::string Input::accept(::Key key, ::KeyAction action) {
  if (key == ::Key::LEFT_SHIFT) {
    leftShift_ = action != ::KeyAction::RELEASE;
    return {};
  }
  if (key == ::Key::RIGHT_SHIFT) {
    rightShift_ = action != ::KeyAction::RELEASE;
    return {};
  }
  if (key == ::Key::CAPS_LOCK) {
    if (action == ::KeyAction::PRESS) {
      capsLock_ = !capsLock_;
    }
    return {};
  }
  if (action == ::KeyAction::RELEASE) {
    return {};
  }

  if (key == ::Key::BACKSPACE) {
    if (editing_.empty()) {
      return {};
    }
    editing_.pop_back();
    return "\b";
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
    return "\n";
  }

  auto character = characterFor(key);
  if (!character || (editing_.size() + 1 >= kMaximumLine) ||
      (queued_ + editing_.size() + 2 > kMaximumQueued)) {
    return {};
  }

  editing_ += character;
  return std::string(1, character);
}

std::string Input::read(size_t count) {
  if (!count || lines_.empty()) {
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
} // namespace desktop::console

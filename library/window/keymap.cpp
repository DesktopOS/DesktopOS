/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Keyboard text
 *   Desktop Window Library
 **********************************************************/
#include <keyboard.capnp.h>
#include <window/keymap.h>

// No channels or system calls, so this also compiles for the build machine's test.
namespace desktop::window {
namespace {

// The US layout's printing keys other than the letters, unshifted and shifted.
struct Pair {
  ::Key key;
  char plain;
  char shifted;
};
constexpr Pair kPairs[] = {
    {::Key::DIGIT0, '0', ')'},        {::Key::DIGIT1, '1', '!'},
    {::Key::DIGIT2, '2', '@'},        {::Key::DIGIT3, '3', '#'},
    {::Key::DIGIT4, '4', '$'},        {::Key::DIGIT5, '5', '%'},
    {::Key::DIGIT6, '6', '^'},        {::Key::DIGIT7, '7', '&'},
    {::Key::DIGIT8, '8', '*'},        {::Key::DIGIT9, '9', '('},
    {::Key::GRAVE, '`', '~'},         {::Key::MINUS, '-', '_'},
    {::Key::EQUAL, '=', '+'},         {::Key::LEFT_BRACKET, '[', '{'},
    {::Key::RIGHT_BRACKET, ']', '}'}, {::Key::BACKSLASH, '\\', '|'},
    {::Key::SEMICOLON, ';', ':'},     {::Key::APOSTROPHE, '\'', '"'},
    {::Key::COMMA, ',', '<'},         {::Key::PERIOD, '.', '>'},
    {::Key::SLASH, '/', '?'},         {::Key::SPACE, ' ', ' '},
};

// The keypad types as Num Lock does when on, which nothing tracks; Shift does not change it.
char keypad(::Key key) {
  switch (key) {
  case ::Key::KP_DIVIDE:
    return '/';
  case ::Key::KP_MULTIPLY:
    return '*';
  case ::Key::KP_SUBTRACT:
    return '-';
  case ::Key::KP_ADD:
    return '+';
  case ::Key::KP_DECIMAL:
    return '.';
  case ::Key::KP_EQUAL:
    return '=';
  default:
    if ((key >= ::Key::KP0) && (key <= ::Key::KP9)) {
      return static_cast<char>('0' + static_cast<unsigned>(key) -
                               static_cast<unsigned>(::Key::KP0));
    }
    return 0;
  }
}
} // namespace

std::string Keymap::key(uint16_t code, uint8_t action) {
  auto key = static_cast<::Key>(code);
  auto held = static_cast<::KeyAction>(action) != ::KeyAction::RELEASE;
  switch (key) {
  case ::Key::LEFT_SHIFT:
    leftShift_ = held;
    return {};
  case ::Key::RIGHT_SHIFT:
    rightShift_ = held;
    return {};
  case ::Key::CAPS_LOCK:
    if (static_cast<::KeyAction>(action) == ::KeyAction::PRESS) {
      capsLock_ = !capsLock_;
    }
    return {};
  default:
    break;
  }
  if (!held) {
    return {};
  }

  auto shifted = leftShift_ || rightShift_;
  if ((key >= ::Key::A) && (key <= ::Key::Z)) {
    auto offset = static_cast<unsigned>(key) - static_cast<unsigned>(::Key::A);
    // Caps Lock reverses Shift for letters only, as on every keyboard.
    return std::string(1, static_cast<char>((shifted != capsLock_ ? 'A' : 'a') + offset));
  }
  for (const auto &pair : kPairs) {
    if (pair.key == key) {
      return std::string(1, shifted ? pair.shifted : pair.plain);
    }
  }
  if (auto character = keypad(key)) {
    return std::string(1, character);
  }
  return {};
}

void Keymap::reset() { leftShift_ = rightShift_ = false; }
} // namespace desktop::window

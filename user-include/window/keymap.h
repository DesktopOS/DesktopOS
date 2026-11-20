/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Keyboard text
 *   Desktop Window Library
 **********************************************************/
#pragma once
#include <cstdint>
#include <desktop/export.h>
#include <string>

namespace desktop::window {

// The text keys type under the US layout. The compositor keeps one for the seat and sends its text
// with each key event (Event::text), so clients read text rather than each mapping keys. See
// services/windows.md#keyboard-text.
class Export Keymap {
public:
  // Follows one key event, a drivers/keyboard.capnp Key and KeyAction by ordinal, and returns the
  // UTF-8 it types: for a press or repeat of a key that types, under Shift and Caps Lock. Empty for
  // a release, a modifier, and a key whose meaning is not text, such as Enter, Tab, Backspace and
  // Escape. Control, Alt and Super do not change it, so a client sees which letter Control+C is.
  std::string key(uint16_t code, uint8_t action);

  // Forgets the held Shift keys, as when input is lost. Caps Lock stays as it was.
  void reset();

  // Whether Caps Lock is on: each press of it, from any keyboard, turns it over.
  bool capsLock() const { return capsLock_; }

private:
  bool leftShift_ = false;
  bool rightShift_ = false;
  bool capsLock_ = false;
};
} // namespace desktop::window

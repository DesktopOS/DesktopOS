/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
// The US keymap on the build machine: letters under Shift and Caps Lock, punctuation, the keypad,
// and the keys that type nothing. See keymap.cpp.
#include <cstdio>
#include <keyboard.capnp.h>
#include <string>
#include <window/keymap.h>

namespace {
int failures = 0;

void check(const char *name, bool passed) {
  if (!passed) {
    std::fprintf(stderr, "FAILED: %s\n", name);
    ++failures;
  }
}

std::string event(desktop::window::Keymap &keymap, ::Key key,
                  ::KeyAction action = ::KeyAction::PRESS) {
  return keymap.key(static_cast<uint16_t>(key), static_cast<uint8_t>(action));
}
} // namespace

int main() {
  desktop::window::Keymap keymap;
  check("a letter types itself", event(keymap, ::Key::A) == "a");
  check("a release types nothing", event(keymap, ::Key::A, ::KeyAction::RELEASE).empty());
  check("a repeat types again", event(keymap, ::Key::A, ::KeyAction::REPEAT) == "a");

  event(keymap, ::Key::LEFT_SHIFT);
  check("Shift capitalizes", event(keymap, ::Key::B) == "B");
  check("and shifts punctuation", event(keymap, ::Key::DIGIT2) == "@" &&
                                      event(keymap, ::Key::SLASH) == "?" &&
                                      event(keymap, ::Key::APOSTROPHE) == "\"");
  event(keymap, ::Key::LEFT_SHIFT, ::KeyAction::RELEASE);
  check("until it is released", event(keymap, ::Key::DIGIT2) == "2");

  event(keymap, ::Key::CAPS_LOCK);
  event(keymap, ::Key::CAPS_LOCK, ::KeyAction::REPEAT);
  event(keymap, ::Key::CAPS_LOCK, ::KeyAction::RELEASE);
  check("Caps Lock capitalizes letters", event(keymap, ::Key::C) == "C");
  check("but not punctuation", event(keymap, ::Key::MINUS) == "-");
  event(keymap, ::Key::RIGHT_SHIFT);
  check("and Shift reverses it", event(keymap, ::Key::C) == "c");
  event(keymap, ::Key::RIGHT_SHIFT, ::KeyAction::RELEASE);
  event(keymap, ::Key::CAPS_LOCK);
  check("a second press turns it off", event(keymap, ::Key::C) == "c");

  check("the keypad types digits",
        event(keymap, ::Key::KP7) == "7" && event(keymap, ::Key::KP_DECIMAL) == ".");
  check("space types", event(keymap, ::Key::SPACE) == " ");
  for (auto key : {::Key::ENTER, ::Key::TAB, ::Key::BACKSPACE, ::Key::ESCAPE, ::Key::LEFT,
                   ::Key::F1, ::Key::LEFT_CONTROL, ::Key::LEFT_ALT, ::Key::LEFT_SUPER}) {
    check("a key whose meaning is not text types nothing", event(keymap, key).empty());
  }

  event(keymap, ::Key::LEFT_CONTROL);
  check("Control does not change the text", event(keymap, ::Key::C) == "c");

  event(keymap, ::Key::LEFT_SHIFT);
  keymap.reset();
  check("a reset forgets Shift", event(keymap, ::Key::D) == "d");

  if (failures) {
    std::fprintf(stderr, "%d keymap check(s) failed\n", failures);
    return 1;
  }
  return 0;
}

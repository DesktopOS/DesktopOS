/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The host's keys and buttons as Linux numbers them
 *   Desktop VM Manager
 **********************************************************/
#pragma once
#include <cstdint>
#include <keyboard.capnp.h>
#include <pointer.capnp.h>

namespace desktop::vms::worker {

// Linux's codes for the modifiers the bridge is sent of itself.
inline constexpr uint32_t kLinuxLeftControl = 29;
inline constexpr uint32_t kLinuxLeftShift = 42;

// The code Linux's input-event-codes.h gives `key`, or zero for one it is not sent.
constexpr uint32_t linuxKey(::Key key) {
  switch (key) {
  case ::Key::ESCAPE:
    return 1;
  case ::Key::DIGIT1:
    return 2;
  case ::Key::DIGIT2:
    return 3;
  case ::Key::DIGIT3:
    return 4;
  case ::Key::DIGIT4:
    return 5;
  case ::Key::DIGIT5:
    return 6;
  case ::Key::DIGIT6:
    return 7;
  case ::Key::DIGIT7:
    return 8;
  case ::Key::DIGIT8:
    return 9;
  case ::Key::DIGIT9:
    return 10;
  case ::Key::DIGIT0:
    return 11;
  case ::Key::MINUS:
    return 12;
  case ::Key::EQUAL:
    return 13;
  case ::Key::BACKSPACE:
    return 14;
  case ::Key::TAB:
    return 15;
  case ::Key::Q:
    return 16;
  case ::Key::W:
    return 17;
  case ::Key::E:
    return 18;
  case ::Key::R:
    return 19;
  case ::Key::T:
    return 20;
  case ::Key::Y:
    return 21;
  case ::Key::U:
    return 22;
  case ::Key::I:
    return 23;
  case ::Key::O:
    return 24;
  case ::Key::P:
    return 25;
  case ::Key::LEFT_BRACKET:
    return 26;
  case ::Key::RIGHT_BRACKET:
    return 27;
  case ::Key::ENTER:
    return 28;
  case ::Key::LEFT_CONTROL:
    return kLinuxLeftControl;
  case ::Key::A:
    return 30;
  case ::Key::S:
    return 31;
  case ::Key::D:
    return 32;
  case ::Key::F:
    return 33;
  case ::Key::G:
    return 34;
  case ::Key::H:
    return 35;
  case ::Key::J:
    return 36;
  case ::Key::K:
    return 37;
  case ::Key::L:
    return 38;
  case ::Key::SEMICOLON:
    return 39;
  case ::Key::APOSTROPHE:
    return 40;
  case ::Key::GRAVE:
    return 41;
  case ::Key::LEFT_SHIFT:
    return kLinuxLeftShift;
  case ::Key::BACKSLASH:
    return 43;
  case ::Key::Z:
    return 44;
  case ::Key::X:
    return 45;
  case ::Key::C:
    return 46;
  case ::Key::V:
    return 47;
  case ::Key::B:
    return 48;
  case ::Key::N:
    return 49;
  case ::Key::M:
    return 50;
  case ::Key::COMMA:
    return 51;
  case ::Key::PERIOD:
    return 52;
  case ::Key::SLASH:
    return 53;
  case ::Key::RIGHT_SHIFT:
    return 54;
  case ::Key::KP_MULTIPLY:
    return 55;
  case ::Key::LEFT_ALT:
    return 56;
  case ::Key::SPACE:
    return 57;
  case ::Key::CAPS_LOCK:
    return 58;
  case ::Key::F1:
    return 59;
  case ::Key::F2:
    return 60;
  case ::Key::F3:
    return 61;
  case ::Key::F4:
    return 62;
  case ::Key::F5:
    return 63;
  case ::Key::F6:
    return 64;
  case ::Key::F7:
    return 65;
  case ::Key::F8:
    return 66;
  case ::Key::F9:
    return 67;
  case ::Key::F10:
    return 68;
  case ::Key::SCROLL_LOCK:
    return 70;
  case ::Key::KP7:
    return 71;
  case ::Key::KP8:
    return 72;
  case ::Key::KP9:
    return 73;
  case ::Key::KP_SUBTRACT:
    return 74;
  case ::Key::KP4:
    return 75;
  case ::Key::KP5:
    return 76;
  case ::Key::KP6:
    return 77;
  case ::Key::KP_ADD:
    return 78;
  case ::Key::KP1:
    return 79;
  case ::Key::KP2:
    return 80;
  case ::Key::KP3:
    return 81;
  case ::Key::KP0:
    return 82;
  case ::Key::KP_DECIMAL:
    return 83;
  case ::Key::F11:
    return 87;
  case ::Key::F12:
    return 88;
  case ::Key::KP_ENTER:
    return 96;
  case ::Key::RIGHT_CONTROL:
    return 97;
  case ::Key::KP_DIVIDE:
    return 98;
  case ::Key::PRINT_SCREEN:
    return 99;
  case ::Key::RIGHT_ALT:
    return 100;
  case ::Key::HOME:
    return 102;
  case ::Key::UP:
    return 103;
  case ::Key::PAGE_UP:
    return 104;
  case ::Key::LEFT:
    return 105;
  case ::Key::RIGHT:
    return 106;
  case ::Key::END:
    return 107;
  case ::Key::DOWN:
    return 108;
  case ::Key::PAGE_DOWN:
    return 109;
  case ::Key::INSERT:
    return 110;
  case ::Key::DELETE:
    return 111;
  case ::Key::KP_EQUAL:
    return 117;
  case ::Key::PAUSE:
    return 119;
  // Only a window that has captured the keyboard hears these.
  case ::Key::LEFT_SUPER:
    return 125;
  case ::Key::RIGHT_SUPER:
    return 126;
  case ::Key::MENU:
    return 127;
  case ::Key::F13:
    return 183;
  case ::Key::F14:
    return 184;
  case ::Key::F15:
    return 185;
  case ::Key::F16:
    return 186;
  case ::Key::F17:
    return 187;
  case ::Key::F18:
    return 188;
  case ::Key::F19:
    return 189;
  case ::Key::F20:
    return 190;
  case ::Key::F21:
    return 191;
  case ::Key::F22:
    return 192;
  case ::Key::F23:
    return 193;
  case ::Key::F24:
    return 194;
  // Num Lock is left out: the bridge's is always on, as the host's keypad types digits whether or
  // not it is.
  default:
    return 0;
  }
}

// The code Linux gives `button`, or zero.
constexpr uint32_t linuxButton(::Button button) {
  switch (button) {
  case ::Button::LEFT:
    return 0x110;
  case ::Button::RIGHT:
    return 0x111;
  case ::Button::MIDDLE:
    return 0x112;
  case ::Button::BACK:
    return 0x113;
  case ::Button::FORWARD:
    return 0x114;
  default:
    return 0;
  }
}
} // namespace desktop::vms::worker

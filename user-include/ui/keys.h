#pragma once
#include <string>

// The keys a window's controls and commands are given: a key that does not type, by its name, or
// the text one that does types, with the modifiers held. See library/ui/README.md#interaction.
namespace desktop::ui {

// A key that does not type, or Character for one that does, which a KeyPress names by its text.
enum class Key {
  Tab,
  Enter,
  Space,
  Backspace,
  Delete,
  Insert,
  Left,
  Right,
  Home,
  End,
  Up,
  Down,
  PageUp,
  PageDown,
  Escape,
  F1,
  F2,
  F3,
  F4,
  F5,
  F6,
  F7,
  F8,
  F9,
  F10,
  F11,
  F12,
  Character
};

// A key pressed with the modifiers held. Typing without Control or Alt reaches a tree as text
// (Tree::text) instead, so Character arrives here only with one of them held: Control+Z, Alt+F.
// Controls decide what a chord means, as a text field takes Control+Z to undo.
struct KeyPress {
  Key key = Key::Character;
  bool shift = false, control = false, repeat = false, alt = false;

  // What a Character key types, which neither Control nor Alt changes: "z" for Control+Z, "Z" for
  // Control+Shift+Z and "<" for Alt+Shift+Comma (services/windows.md#keyboard-text).
  std::string text;

  // Whether it is the Character key typing the ASCII `letter`, in either case.
  bool letter(char letter) const {
    return key == Key::Character && text.size() == 1 &&
           (text[0] == letter || (text[0] >= 'A' && text[0] <= 'Z' && text[0] + 32 == letter));
  }
};

} // namespace desktop::ui

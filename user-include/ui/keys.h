#pragma once
#include <optional>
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

// The motion Control with a letter makes wherever text is edited, as the key that makes it: A and E
// go to the start and end of the line, B and F a character back and forward, and P and N a line up
// and down. None for any other letter. See library/ui/README.md#text-editing.
constexpr std::optional<Key> motionOf(char letter) {
  switch (letter) {
  case 'a':
    return Key::Home;
  case 'e':
    return Key::End;
  case 'b':
    return Key::Left;
  case 'f':
    return Key::Right;
  case 'p':
    return Key::Up;
  case 'n':
    return Key::Down;
  default:
    return std::nullopt;
  }
}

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

  // The motion it makes as Control with a letter (motionOf), Shift selecting as it goes, or none.
  std::optional<Key> motion() const {
    if (key != Key::Character || !control || alt || text.size() != 1) {
      return std::nullopt;
    }
    bool capital = text[0] >= 'A' && text[0] <= 'Z';
    return motionOf(capital ? static_cast<char>(text[0] + 32) : text[0]);
  }

  // The key that deletes a character that it stands for as Control with a letter wherever text is
  // edited: Backspace for H and Delete for D. None with Shift held, or for any other press.
  std::optional<Key> deletion() const {
    if (!control || alt || shift) {
      return std::nullopt;
    }
    return letter('h')   ? std::optional(Key::Backspace)
           : letter('d') ? std::optional(Key::Delete)
                         : std::nullopt;
  }

  // Whether it deletes to the end of the line wherever text is edited: Control+K.
  bool deletesLine() const { return control && !alt && !shift && letter('k'); }

  // Whether it moves or deletes by a word: Left, Right, Backspace or Delete with Alt, or with
  // Control, though the compositor keeps Control+Left and Control+Right unless Shift is held too
  // (services/windows.md#workspaces).
  bool byWord() const {
    return (key == Key::Left || key == Key::Right || key == Key::Backspace || key == Key::Delete) &&
           alt != control;
  }
};

} // namespace desktop::ui

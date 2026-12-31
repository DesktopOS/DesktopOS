/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Terminal keys
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <cstdint>
#include <keyboard.capnp.h>
#include <set>
#include <string>
#include <string_view>

namespace desktop::terminal {

// Key events turned into the bytes a terminal sends, the same in every mode but that of the cursor
// keys, until a program asks for more of them (setKeyboard): what a key types, as the compositor's
// keymap gives it, and what a terminal sends for the rest -- Control and Alt combinations, Enter,
// Backspace, navigation and function keys. What happens to the bytes then is the line discipline's
// (library/base-cpp/discipline.h).
//
// The keys that move the view through the scrollback are the Terminal's own and send nothing; its
// commands' keys, such as Control+Shift+N, are taken before keys reach this
// (services/terminal.md#menu). Kept apart from display and RPC, so every key can be tested without
// a device or another process.
class Keys {
public:
  enum class ViewCommand {
    kNone,
    kPageUp,
    kPageDown,
    kOldest,
    kLive,
  };

  // The bytes one key event sends, with the text it types as the compositor's keymap gives it
  // (window::Event::text). Empty for a modifier, a release, a view shortcut or a key that sends
  // nothing.
  std::string accept(::Key key, ::KeyAction action, std::string_view text);

  // Whether the program asked for application cursor keys (Mode::kApplicationCursor): the arrows,
  // Home and End pressed alone then send ESC O and their letter, as terminfo describes an xterm's.
  void setApplicationCursor(bool enabled) { applicationCursor_ = enabled; }

  // The KeyboardFlags (escape.h) the program asked for. With any, keys are sent as kitty's keyboard
  // protocol has them, releases among them where asked for. See
  // services/terminal.md#the-keyboard-protocol.
  void setKeyboard(unsigned flags) { keyboard_ = flags; }

  // What an arrow key pressed alone `count` times sends, as the wheel does on a screen of a
  // program's own, which has nothing else for it to scroll, and a click in a shell's prompt does.
  // See services/terminal.md#the-alternate-screen.
  std::string arrows(::Key key, uint32_t count) const;

  // Pasted UTF-8 text as the bytes typing it would send. Its line breaks (CR, LF or CRLF) become
  // Enter's carriage return and its tabs Tab; other control characters, Escape among them, are
  // dropped, so a paste cannot carry commands to the terminal or the program. `bracketed` wraps it
  // in the ESC [ 200 ~ and ESC [ 201 ~ markers. A nonzero `lineLimit` ends the paste before the
  // first line that, with its line break, would be longer, so that a line editor holding lines to
  // that bound never receives one cut short. See services/terminal.md#copy-and-paste.
  std::string paste(std::string_view text, bool bracketed, size_t lineLimit = 0);

  // Whether Shift is held, which extends a selection rather than starting one.
  bool shifted() const { return leftShift_ || rightShift_; }

  // Whether Control is held, which makes a click on a link open it.
  bool control() const { return leftControl_ || rightControl_; }

  bool alt() const { return leftAlt_ || rightAlt_; }

  // What the last event asked of the Terminal rather than the program. Shift+Page Up/Down and
  // Shift+Home/End are consumed; ordinary typing requests the live view. See services/terminal.md.
  ViewCommand viewCommand() const { return viewCommand_; }

  // Focus loss and queue reset can omit releases. Forget held modifiers.
  void resetKeys();

private:
  std::string modified(const char *sequence) const;

  // The bytes for an event under keyboard_. One a sequence was sent for is noted in told_, so that
  // no key is let go that was not pressed.
  std::string encoded(::Key key, ::KeyAction action, std::string_view text);

  bool leftShift_ = false;
  bool rightShift_ = false;
  bool leftControl_ = false;
  bool rightControl_ = false;
  bool leftAlt_ = false;
  bool rightAlt_ = false;
  bool applicationCursor_ = false;
  unsigned keyboard_ = 0;
  std::set<::Key> told_;
  ViewCommand viewCommand_ = ViewCommand::kNone;
};

// `text` as one word of a shell's command line, as a Terminal types a path dropped on it: as it is
// when it holds only characters no shell treats specially, in single quotes when it holds others,
// and as $'...', with \\, \' and \xHH for every control character, when it holds a control
// character, so that no line break or Escape in a name reaches the line editor. See
// services/terminal.md#dropping-files.
std::string shellQuoted(std::string_view text);
} // namespace desktop::terminal

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Terminal input
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>
#include <deque>
#include <keyboard.capnp.h>
#include <string>
#include <string_view>

namespace desktop::terminal {

// The input mode, which termios calls the line discipline.
//
// The defaults are the traditional terminal behavior: line editing and echo, with the line
// delivered on Enter. See services/terminal.md for what raw mode covers.
struct Mode {
  bool canonical = true;
  bool echo = true;

  // Signal-key handling produces an interrupt event for the Terminal to deliver. The minimum read
  // size round-trips but is not enforced: raw reads become ready with one byte.
  bool signals = true;
  uint8_t minimum = 1;
};

// Key events turned into terminal input, and the single input queue shared by the terminal's
// callers. What a key types comes from the compositor's keymap; this adds what a terminal sends for
// the rest: Control and Alt combinations, navigation keys and the line discipline.
//
// Display and RPC are kept outside, so every editing rule can be tested without a device or another
// process.
//
// The mode lives here rather than per caller because there is one keyboard and one screen, so there
// is one of these, as with a traditional tty.
class Input {
public:
  enum class ViewCommand { kNone, kPageUp, kPageDown, kOldest, kLive };

  static constexpr size_t kMaximumLine = 4096;
  static constexpr size_t kMaximumQueued = 64 * 1024;

  // Applies one key event, with the text it types as the compositor's keymap gives it
  // (window::Event::text), and returns exactly what should be echoed. Empty is a modifier, release,
  // unsupported key, echo turned off, or input refused because its bound is full.
  std::string accept(::Key key, ::KeyAction action, std::string_view text);

  // Applies pasted UTF-8 text as typing, returning what should be echoed. Its line breaks (CR, LF
  // or CRLF) are Enter and its tabs Tab; other control characters, Escape among them, are dropped,
  // so a paste cannot carry commands to the terminal or the program. In raw mode `bracketed` wraps
  // it in the ESC [ 200 ~ and ESC [ 201 ~ markers. A raw paste the queue cannot hold is dropped
  // whole; a canonical one keeps the lines before the first that exceeds a bound. See
  // services/terminal.md#copy-and-paste.
  std::string paste(std::string_view text, bool bracketed);

  // Whether Shift is held, which extends a selection rather than starting one.
  bool shifted() const { return leftShift_ || rightShift_; }

  // The last event's local view action. Shift+Page Up/Down and Shift+Home/End are consumed in both
  // modes; ordinary typing requests the live view even when echo is disabled.
  ViewCommand viewCommand() const { return viewCommand_; }

  // Focus loss and queue reset can omit releases. Forget held modifiers without discarding input.
  void resetKeys();

  // Whether the last accepted key was the terminal's interrupt character. Taking it clears it;
  // the event belongs to the terminal rather than to the byte queue a reader consumes.
  bool takeInterrupt() {
    auto interrupted = interrupted_;
    interrupted_ = false;
    return interrupted;
  }

  bool readable() const { return mode_.canonical ? !lines_.empty() : !bytes_.empty(); }

  // Returns what a reader may have. In canonical mode this is at most one committed line: a small
  // count takes a prefix and leaves the rest at the front, and zero or no complete line returns
  // empty. In raw mode it is whatever has been typed, up to count.
  std::string read(size_t count);

  const Mode &mode() const { return mode_; }

  // Changes the mode, carrying anything typed but not yet read into the new discipline rather than
  // dropping it: input typed ahead while a program was starting belongs to this terminal regardless
  // of the mode the program then chooses.
  void setMode(const Mode &mode);

private:
  // What a key types: its text, or a tab for Tab.
  std::string typed(::Key key, std::string_view text) const;

  // The bytes a navigation key sends, or null for a key that is not one.
  static const char *sequenceFor(::Key key);

  std::string edit(::Key key, const std::string &text);

  // Canonical editing: adds text to the line, and commits it as Enter does. Each refuses what would
  // exceed a bound, returning false and leaving the line unchanged.
  bool insert(std::string_view text);
  bool commit();
  std::string send(std::string bytes);

  bool control() const { return leftControl_ || rightControl_; }
  bool alt() const { return leftAlt_ || rightAlt_; }

  // Everything typed and not yet read, removed from whichever discipline holds it.
  std::string drain();

  // Drops every byte and line waiting to be read, as an ISIG interrupt does.
  void discard();

  // Puts bytes back into the current discipline.
  void fill(const std::string &bytes);

  bool leftShift_ = false;
  bool rightShift_ = false;
  bool leftControl_ = false;
  bool rightControl_ = false;
  bool leftAlt_ = false;
  bool rightAlt_ = false;

  Mode mode_;

  // Canonical mode: the line being edited, and committed lines not yet read.
  std::string editing_;
  std::deque<std::string> lines_;
  size_t lineOffset_ = 0;

  // Raw mode: unread bytes, with no line boundaries.
  std::string bytes_;

  size_t queued_ = 0;
  bool interrupted_ = false;
  ViewCommand viewCommand_ = ViewCommand::kNone;
};
} // namespace desktop::terminal

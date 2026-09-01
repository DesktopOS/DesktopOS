/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Console input
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>
#include <deque>
#include <keyboard.capnp.h>
#include <string>

namespace desktop::console {

// How the console is reading, which is what termios calls the line discipline.
//
// The defaults are what a console has always done: it edits the line, it echoes it, and a reader
// sees it when Enter does. See services/terminal.md for what raw mode is and is not.
struct Mode {
  bool canonical = true;
  bool echo = true;

  // Carried so that a caller's read, edit and write of the mode round-trips. Nothing delivers a
  // signal, and a read waits for one byte whatever this says.
  bool signals = true;
  uint8_t minimum = 1;
};

// US keyboard translation and the one input queue shared by the console's callers.
//
// Display and RPC are deliberately outside it, which makes every editing rule exercisable without
// either a device or another process.
//
// The mode is here rather than beside a caller because there is one keyboard and one screen, so
// there is one of these -- which is what a tty has always been.
class Input {
public:
  static constexpr size_t kMaximumLine = 4096;
  static constexpr size_t kMaximumQueued = 64 * 1024;

  // Applies one key event and returns exactly what should be echoed. Empty is a modifier, release,
  // unsupported key, echo turned off, or input refused because its bound is full.
  std::string accept(::Key key, ::KeyAction action);

  // Whether the last accepted key was the terminal's interrupt character. Taking it clears it;
  // the event belongs to the console rather than to the byte queue a reader consumes.
  bool takeInterrupt() {
    auto interrupted = interrupted_;
    interrupted_ = false;
    return interrupted;
  }

  bool readable() const { return mode_.canonical ? !lines_.empty() : !bytes_.empty(); }

  // What a reader may have. In canonical mode this is at most one committed line: a small count
  // consumes a prefix and leaves its remainder at the front, and zero or no complete line answers
  // empty. In raw mode it is whatever has been typed, up to count.
  std::string read(size_t count);

  const Mode &mode() const { return mode_; }

  // Changes it, carrying whatever has been typed and not yet read into the new discipline rather
  // than dropping it: somebody who typed ahead while a program was starting typed it at this
  // terminal, and which discipline the program then asked for is not their business.
  void setMode(const Mode &mode);

private:
  char characterFor(::Key key) const;

  // The bytes a navigation key sends, or null for a key that is not one.
  static const char *sequenceFor(::Key key);

  std::string edit(::Key key, char character);
  std::string send(std::string bytes);

  bool control() const { return leftControl_ || rightControl_; }
  bool alt() const { return leftAlt_ || rightAlt_; }

  // Everything typed and not yet read, taken out of whichever discipline holds it.
  std::string drain();

  // Drops every byte and line waiting to be read, as an ISIG interrupt does.
  void discard();

  // And put back into whichever holds it now.
  void fill(const std::string &bytes);

  bool leftShift_ = false;
  bool rightShift_ = false;
  bool capsLock_ = false;
  bool leftControl_ = false;
  bool rightControl_ = false;
  bool leftAlt_ = false;
  bool rightAlt_ = false;

  Mode mode_;

  // Canonical mode: the line being typed, and the committed lines nobody has read yet.
  std::string editing_;
  std::deque<std::string> lines_;
  size_t lineOffset_ = 0;

  // Raw mode: the bytes nobody has read yet, with no line boundaries in them.
  std::string bytes_;

  size_t queued_ = 0;
  bool interrupted_ = false;
};
} // namespace desktop::console

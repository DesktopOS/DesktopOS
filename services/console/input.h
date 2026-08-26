/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Canonical console input
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <cstddef>
#include <deque>
#include <keyboard.capnp.h>
#include <string>

namespace desktop::console {

// US keyboard translation and the one canonical input queue shared by the console's callers.
// Display and RPC are deliberately outside it, which makes every editing rule exercisable without
// either a device or another process.
class Input {
public:
  static constexpr size_t kMaximumLine = 4096;
  static constexpr size_t kMaximumQueued = 64 * 1024;

  // Applies one key event and returns exactly what should be echoed. Empty is a modifier, release,
  // unsupported key or input refused because its bound is full.
  std::string accept(::Key key, ::KeyAction action);

  bool readable() const { return !lines_.empty(); }

  // At most one committed line. A small count consumes a prefix and leaves its remainder at the
  // front; zero and no complete line both answer empty.
  std::string read(size_t count);

private:
  char characterFor(::Key key) const;

  bool leftShift_ = false;
  bool rightShift_ = false;
  bool capsLock_ = false;
  std::string editing_;
  std::deque<std::string> lines_;
  size_t lineOffset_ = 0;
  size_t queued_ = 0;
};
} // namespace desktop::console

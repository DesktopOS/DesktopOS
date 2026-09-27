/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   When the screen goes dark
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <cstdint>
#include <optional>
#include <vector>

namespace desktop::compositor {

// Decides when the screen blanks for want of input, and which input waking it is kept from windows.
//
// Pure policy, like the Seat: times are microseconds on the monotonic clock, passed in by the
// caller, and nothing here arms a timer or talks to the display. See services/windows.md.
//
// Input is reported a batch at a time, the unit a device read returns: touch() once per batch, then
// pass() for each key or button in it.
class Idle {
public:
  // `timeout` is how long input may stop before the screen blanks; zero never blanks.
  Idle(uint64_t timeout, uint64_t now) : timeout_(timeout), last_(now) {}

  // A new timeout, counted from the last input rather than from now, so shortening it below the
  // time already idle blanks at the next check.
  void setTimeout(uint64_t timeout) { timeout_ = timeout; }

  // Input arrived at `now`. True if the screen was blank, and the caller must light it.
  bool touch(uint64_t now);

  // Whether one key or button event of the batch just touched reaches windows. `action` is the
  // KeyAction or ButtonAction ordinal, which agree on release (0) and press (1); keys also repeat
  // (2).
  //
  // A press in the batch that woke the screen is kept, since it was aimed at a screen showing
  // nothing: a click would land on an unseen button, and a key would type into an unseen window.
  // Its repeats and release are kept too, so no window sees half of a keystroke. A key held since
  // before the screen blanked is released normally.
  bool passKey(uint16_t code, uint8_t action) { return pass(keys_, code, action); }
  bool passButton(uint16_t button, uint8_t action) { return pass(buttons_, button, action); }

  // Whether scrolling in this batch reaches windows. Scrolling that woke the screen moved nothing
  // anyone could see.
  bool passScroll() const { return !waking_; }

  // When the screen should blank, or nothing if it never will: already blank, or no timeout.
  std::optional<uint64_t> deadline() const;

  // True if the deadline has passed at `now`, and the screen is now blank. The caller then blanks
  // the display.
  bool expire(uint64_t now);

  // Marks the screen lit without swallowing anything, for a display that could not blank.
  void light() { blank_ = false; }

  bool blank() const { return blank_; }

private:
  bool pass(std::vector<uint16_t> &held, uint16_t code, uint8_t action);

  uint64_t timeout_;
  uint64_t last_;
  bool blank_ = false;

  // Whether the batch being passed is the one that woke the screen.
  bool waking_ = false;

  // Keys and buttons whose press was kept from windows, until they are released.
  std::vector<uint16_t> keys_;
  std::vector<uint16_t> buttons_;
};
} // namespace desktop::compositor

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   When the screen goes dark
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <cstdint>
#include <optional>
#include <vector>

namespace desktop::compositor {

// Decides when inactivity or a closed lid blanks the screen, when it is dimmed to say that it is
// about to, and which input is kept from windows.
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
  // time already idle blanks at the next check; and the one while the session is locked, which
  // applies when it is the shorter, or zero for none of its own.
  void setTimeout(uint64_t timeout, uint64_t locked = 0) {
    timeout_ = timeout;
    lockedTimeout_ = locked;
  }

  // The session was locked or unlocked at `now`. While it is locked the countdown starts no earlier
  // than when it was, so one that locks itself after a long time idle shows its lock screen first.
  void lock(bool locked, uint64_t now) {
    locked_ = locked;
    lockedAt_ = locked ? now : 0;
  }

  // Input arrived at `now`. True if it wakes the screen. A closed lid keeps it blank.
  bool touch(uint64_t now);

  // Whether a program holding the display shows a window (Power.hold), which keeps the screen from
  // blanking when idle. It does not light a blank screen, and a closed lid blanks regardless. The
  // countdown starts over when the hold ends, as if input had arrived then, so the screen does not
  // go dark the moment a long video ends. True if the deadline changed.
  bool hold(bool held, uint64_t now);

  // A lid reading. True if the desired blank state changed. Closing blanks even with no timeout;
  // reopening lights it and starts a fresh countdown, without swallowing the next input batch.
  // Repeated readings leave the countdown alone.
  bool lid(bool open, uint64_t now);

  // Whether one key or button event of the batch just touched reaches windows. `action` is the
  // KeyAction or ButtonAction ordinal, which agree on release (0) and press (1); keys also repeat
  // (2).
  //
  // A press in the batch that woke the screen is kept, since it was aimed at a screen showing
  // nothing: a click would land on an unseen button, and a key would type into an unseen window.
  // Its repeats and release are kept too, so no window sees half of a keystroke. A key held since
  // before the screen blanked is released normally. Input while the lid is closed follows the
  // same rule, retaining suppressed keys and buttons until released even if the lid reopens.
  bool passKey(uint16_t code, uint8_t action) { return pass(keys_, code, action); }
  bool passButton(uint16_t button, uint8_t action) { return pass(buttons_, button, action); }

  // Whether scrolling in this batch reaches windows. Scrolling that woke the screen moved nothing
  // anyone could see.
  bool passScroll() const { return !waking_; }

  // When the screen should blank, or nothing if it never will: already blank, held, or no timeout.
  std::optional<uint64_t> deadline() const;

  // How long before it blanks the screen is dimmed: this, or a quarter of a shorter timeout.
  static constexpr uint64_t kDimAhead = 8'000'000;

  // Whether the screen is about to blank at `now`, so should be dimmed. Input that brightens it
  // again reaches windows, since the screen showed what it was aimed at.
  bool dimmed(uint64_t now) const;

  // When dimmed() or the blank state next changes after `now` if nothing else does, or nothing.
  std::optional<uint64_t> due(uint64_t now) const;

  // True if the deadline has passed at `now`, and the screen is now blank. The caller then blanks
  // the display.
  bool expire(uint64_t now);

  // Lights the screen at `now` for something that needs a person, as input would, but keeps no
  // input from windows. True if it was dark. A closed lid keeps it blank.
  bool light(uint64_t now);

  // Disables the current blanking policy for a display that could not blank.
  void fail() { blank_ = lidClosed_ = waking_ = false; }

  bool blank() const { return blank_; }

  // When input last arrived, the lid last opened or a hold ended, or when this was made if none
  // has.
  uint64_t last() const { return last_; }

private:
  bool pass(std::vector<uint16_t> &held, uint16_t code, uint8_t action);

  // The timeout that applies, which is the locked session's while it is the shorter.
  uint64_t timeout() const;

  uint64_t timeout_;
  uint64_t lockedTimeout_ = 0;
  uint64_t lockedAt_ = 0;
  bool locked_ = false;
  uint64_t last_;
  bool blank_ = false;
  bool lidClosed_ = false;
  bool held_ = false;

  // Whether this batch woke the screen or arrived while the lid was closed.
  bool waking_ = false;

  // Keys and buttons whose press was kept from windows, until they are released.
  std::vector<uint16_t> keys_;
  std::vector<uint16_t> buttons_;
};
} // namespace desktop::compositor

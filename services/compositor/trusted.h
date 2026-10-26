/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Input reaching the trusted path
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <algorithm>
#include <cstdint>
#include <optional>
#include <vector>

namespace desktop::compositor {

// Which keys and buttons reach a trusted window, the surface the system asks a person something on
// (see services/windows.md, The trusted path).
//
// A program can open such a window under the pointer or while a person is typing, by asking for
// something that needs one, and have a click or a key meant for itself answer it. So nothing is
// delivered until the window has been on screen for kDelay, and a key or button reaches it only if
// its press did: a key held down as the window appears does not repeat into it, and a release
// whose press went elsewhere is not a click.
//
// Pure policy, like Idle: times are microseconds on the monotonic clock, passed in by the caller.
class TrustedInput {
public:
  static constexpr uint64_t kDelay = 500'000;

  // The window was first drawn at `now`. Later calls change nothing, so the delay is counted once.
  void shown(uint64_t now) {
    if (!since_) {
      since_ = now;
    }
  }

  // Whether a key or button event reaches the window. `action` is the KeyAction or ButtonAction
  // ordinal, which agree on release (0) and press (1); keys also repeat (2).
  bool passKey(uint16_t code, uint8_t action, uint64_t now) {
    return pass(keys_, code, action, now);
  }
  bool passButton(uint16_t button, uint8_t action, uint64_t now) {
    return pass(buttons_, button, action, now);
  }

private:
  static constexpr uint8_t kRelease = 0;
  static constexpr uint8_t kPress = 1;

  bool pass(std::vector<uint16_t> &held, uint16_t code, uint8_t action, uint64_t now) {
    auto found = std::ranges::find(held, code);
    if (action != kPress) {
      if (found == held.end()) {
        return false;
      }
      if (action == kRelease) {
        held.erase(found);
      }
      return true;
    }
    if (!since_ || now < *since_ + kDelay) {
      return false;
    }
    if (found == held.end()) {
      held.push_back(code);
    }
    return true;
  }

  std::optional<uint64_t> since_;

  // Keys and buttons whose press reached the window, until they are released.
  std::vector<uint16_t> keys_;
  std::vector<uint16_t> buttons_;
};
} // namespace desktop::compositor

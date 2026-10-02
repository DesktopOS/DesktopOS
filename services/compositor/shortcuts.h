/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Window management shortcuts
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <algorithm>
#include <cstdint>
#include <vector>

namespace desktop::compositor {

// Decides which keys are the compositor's: the Super keys, and every key pressed while one is held.
// See services/workspaces.md.
//
// Pure policy, like Idle: key codes are the Key ordinals from drivers/keyboard.capnp, and the
// caller names which of them are Super, so this is tested on the build machine without the schema.
class Shortcuts {
public:
  explicit Shortcuts(std::vector<uint16_t> super) : super_(std::move(super)) {}

  // Whether one key event reaches windows. `action` is the KeyAction ordinal: release (0), press
  // (1) or repeat (2).
  //
  // A key pressed while Super is held is kept with its repeats and release, even if Super comes up
  // first, so no window sees half of a keystroke. A key held since before Super went down was seen
  // by its window and is released to it normally.
  bool pass(uint16_t code, uint8_t action) {
    auto release = action == 0;
    if (std::ranges::contains(super_, code)) {
      if (release) {
        std::erase(down_, code);
      } else if (!std::ranges::contains(down_, code)) {
        down_.push_back(code);
      }
      return false;
    }
    if (std::ranges::contains(taken_, code)) {
      if (release) {
        std::erase(taken_, code);
      }
      return false;
    }
    if (!release && (action == 1) && !down_.empty()) {
      taken_.push_back(code);
      return false;
    }
    return true;
  }

  // Whether a Super key is held.
  bool held() const { return !down_.empty(); }

private:
  std::vector<uint16_t> super_;

  // The Super keys held, and the keys pressed while one was, until they are released.
  std::vector<uint16_t> down_;
  std::vector<uint16_t> taken_;
};
} // namespace desktop::compositor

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

// What a shortcut asks the compositor to do. See services/windows.md for the keys.
enum class Command {
  kNone,

  // Show the next or previous tab of the focused window's stack.
  kNextTab,
  kPreviousTab,

  // Move the focused window one step toward a side: out of a stack it shares, or into the stack
  // across from one it has alone. See Layout::move.
  kMoveLeft,
  kMoveRight,
  kMoveUp,
  kMoveDown,

  // Focus the window shown in the stack across a side of the focused one.
  kFocusLeft,
  kFocusRight,
  kFocusUp,
  kFocusDown,

  // Enter or leave focus mode, where the focused stack has the whole screen.
  kFocusMode,

  // Float the focused window, or put a floating one back in the tree.
  kFloat,
  kReleasePointer,
};

// What one key event does: whether windows see it, and the command it gives, if any.
struct Shortcut {
  bool pass = true;
  Command command = Command::kNone;
};

// Decides which keys are the compositor's, the Super keys and every key pressed while one is held,
// and what they ask for.
//
// Pure policy, like Idle: key codes are the Key ordinals from drivers/keyboard.capnp, and the
// caller names which of them are Super and Shift, so this is tested on the build machine without
// the schema.
class Shortcuts {
public:
  Shortcuts(std::vector<uint16_t> super, std::vector<uint16_t> shift)
      : super_(std::move(super)), shift_(std::move(shift)) {}

  // Makes Super with `code`, and Shift if `shifted`, give `command`.
  void bind(uint16_t code, bool shifted, Command command) {
    bindings_.push_back({code, shifted, command});
  }

  // One key event. `action` is the KeyAction ordinal: release (0), press (1) or repeat (2).
  //
  // A key pressed while Super is held is kept with its repeats and release, even if Super comes up
  // first, so no window sees half of a keystroke. A key held since before Super went down was seen
  // by its window and is released to it normally. A press or repeat of a bound key gives its
  // command; Shift counts whether or not a window saw it go down.
  Shortcut take(uint16_t code, uint8_t action) {
    auto release = action == 0;
    if (std::ranges::contains(shift_, code)) {
      if (release) {
        std::erase(shifts_, code);
      } else if (!std::ranges::contains(shifts_, code)) {
        shifts_.push_back(code);
      }
    }

    if (std::ranges::contains(super_, code)) {
      if (release) {
        std::erase(down_, code);
      } else if (!std::ranges::contains(down_, code)) {
        down_.push_back(code);
      }
      return {false};
    }

    if (std::ranges::contains(taken_, code)) {
      if (release) {
        std::erase(taken_, code);
        return {false};
      }
      return {false, commandFor(code)};
    }

    if ((action == 1) && !down_.empty()) {
      taken_.push_back(code);
      return {false, commandFor(code)};
    }

    return {};
  }

  // Whether a Super key is held.
  bool held() const { return !down_.empty(); }

private:
  struct Binding {
    uint16_t code;
    bool shifted;
    Command command;
  };

  Command commandFor(uint16_t code) const {
    auto shifted = !shifts_.empty();
    for (const auto &binding : bindings_) {
      if (binding.code == code && binding.shifted == shifted) {
        return binding.command;
      }
    }
    return Command::kNone;
  }

  std::vector<uint16_t> super_;
  std::vector<uint16_t> shift_;
  std::vector<Binding> bindings_;

  // The Super and Shift keys held, and the keys pressed while Super was, until they are released.
  std::vector<uint16_t> down_;
  std::vector<uint16_t> shifts_;
  std::vector<uint16_t> taken_;
};
} // namespace desktop::compositor

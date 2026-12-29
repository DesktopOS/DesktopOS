/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Desktop shortcuts
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <algorithm>
#include <cstdint>
#include <vector>

namespace desktop::compositor {

// What a shortcut asks the compositor to do or request from the focused window. See
// services/windows.md for the keys.
enum class Command {
  kNone,

  // Standard editing requests delivered to the focused window on its input queue.
  kCopy,
  kCut,
  kPaste,
  kSelectAll,

  // Ask the focused window to open what is selected in it, on its input queue like the editing
  // requests. See services/open.md#plumbing.
  kPlumb,

  // Ask the focused window to close, as its frame's close button does.
  kClose,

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

  // Toggle the focused window over the whole display, without chrome or the shell.
  kFullScreen,

  // Float the focused window, or put a floating one back in the tree.
  kFloat,

  // Tell the panel to open or close the launcher. See apps/shell/launcher.md.
  kLauncher,

  // Tell the panel to open the launcher at the clipboard's history. See
  // apps/shell/launcher.md#the-clipboard-menu.
  kClipboard,

  // Tell the panel to open or close the emoji picker. See apps/shell/emoji.md.
  kEmoji,

  // Ask the focused window for its menu, or its application's settings, as standard requests. See
  // services/windows.md, Window menus.
  kMenu,
  kSettings,

  // Give the focused window the key as a chord of its own, on its input queue: a key the compositor
  // has no use for, pressed with Super or with Super and Shift. See services/windows.md#input.
  kChord,

  // End relative pointer and keyboard capture.
  kReleaseCapture,

  // Show the workspace at a position, or send the focused window there, counted from zero; the
  // position after the last makes a new workspace. See Shortcut::argument.
  kShowWorkspace,
  kSendToWorkspace,

  // Show the workspace before or after the one shown, or take the focused window there and show it.
  kPreviousWorkspace,
  kNextWorkspace,
  kCarryToPreviousWorkspace,
  kCarryToNextWorkspace,

  // Make a workspace after the last and show it, or delete the one shown.
  kNewWorkspace,
  kDeleteWorkspace,

  // Move the workspace shown on the current output to the output beside it on a side.
  kWorkspaceToLeft,
  kWorkspaceToRight,
  kWorkspaceToUp,
  kWorkspaceToDown,

  // Tell the panel to label the focused window's controls, or take the labels away. See
  // apps/shell/README.md#keyboard-hints.
  kHints,

  // Lock the session. See services/windows.md, The locked session.
  kLock,

  // Tell the panel to take a screenshot of the screen, the focused window or what a person selects.
  // See apps/shell/README.md#screenshots.
  kScreenshotScreen,
  kScreenshotWindow,
  kScreenshotSelection,

  // Tell the panel to go to the most urgent status. See services/status.md#the-status-key.
  kStatus,
};

// What one key event does: whether windows see it, and the command it gives, if any, with the
// argument it was bound with.
struct Shortcut {
  bool pass = true;
  Command command = Command::kNone;
  uint32_t argument = 0;
};

// The modifiers a binding needs, besides Super for one made with bind, combined with |. A binding
// matches only with exactly these held, so one with Shift does not answer while Control is held
// too.
struct Modifier {
  static constexpr uint8_t kNone = 0;
  static constexpr uint8_t kShift = 1;
  static constexpr uint8_t kControl = 2;
  static constexpr uint8_t kAlt = 4;
};

// Decides which keys are the compositor's, the Super keys, every key pressed while one is held and
// the few bound without Super, and what they ask for. While the focused window has captured the
// keyboard, they are the window's instead, except a key bound to kReleaseCapture; while it has
// captured the pointer, as a game does, the keys bound without Super are.
//
// Pure policy, like Idle: key codes are the Key ordinals from drivers/keyboard.capnp, and the
// caller names which of them are Super, Shift, Control and Alt, so this is tested on the build
// machine without the schema.
class Shortcuts {
public:
  Shortcuts(std::vector<uint16_t> super, std::vector<uint16_t> shift,
            std::vector<uint16_t> control = {}, std::vector<uint16_t> alt = {})
      : super_(std::move(super)), shift_(std::move(shift)), control_(std::move(control)),
        alt_(std::move(alt)) {}

  // Makes Super with `code` and exactly `modifiers` give `command`, with `argument`.
  void bind(uint16_t code, uint8_t modifiers, Command command, uint32_t argument = 0) {
    bindings_.push_back({code, modifiers, command, argument, true});
  }

  // Makes `code` with exactly `modifiers` and no Super give `command`. No window sees the key, so
  // the combination should be one no program needs: with Control or Alt, or a key made for the
  // command.
  void bindWithoutSuper(uint16_t code, uint8_t modifiers, Command command, uint32_t argument = 0) {
    bindings_.push_back({code, modifiers, command, argument, false});
  }

  // One key event. `action` is the KeyAction ordinal: release (0), press (1) or repeat (2).
  //
  // A key pressed while Super is held is kept with its repeats and release, even if Super comes up
  // first, so no window sees half of a keystroke. A key held since before Super went down was seen
  // by its window and is released to it normally. A press or repeat of a bound key gives its
  // command, except that the toggles, fullscreen, the launcher and the menu, settings, which opens
  // a window, the status key and the screenshots answer only the press. Shift, Control and Alt
  // count whether or not a window saw them go down. A key with no binding, pressed with Super alone
  // or with Shift, gives kChord for its press and repeats.
  //
  // `captured` says the focused window has captured the keyboard. Then a Super press passes, and
  // so does a key pressed while a Super that passed is held, unless it is bound to
  // kReleaseCapture, and one bound without Super. `pointing` says it has captured the pointer,
  // which passes only the last. A key's repeats and release go where its press went, whether or not
  // capture has ended since, and a Super key's too, so a window never sees half of a keystroke
  // either way.
  Shortcut take(uint16_t code, uint8_t action, bool captured = false, bool pointing = false) {
    auto release = action == 0;
    track(shift_, shifts_, code, release);
    track(control_, controls_, code, release);
    track(alt_, alts_, code, release);

    if (std::ranges::contains(super_, code)) {
      if (release) {
        std::erase(down_, code);
        return {std::erase(passed_, code) != 0};
      }
      if (!std::ranges::contains(down_, code)) {
        if (down_.empty()) {
          alone_ = true;
        }
        down_.push_back(code);
        if (captured) {
          passed_.push_back(code);
        }
      }
      return {std::ranges::contains(passed_, code)};
    }

    // Any other key pressed while Super is held, Shift, Control and Alt too, is not asking for the
    // guide.
    if (action == 1 && !down_.empty()) {
      alone_ = false;
    }

    if (auto taken = std::ranges::find(taken_, code, &Taken::code); taken != taken_.end()) {
      if (release) {
        taken_.erase(taken);
        return {false};
      }
      auto result = bound(code, taken->super);
      if (action == 2 && isToggle(result.command)) {
        result.command = Command::kNone;
      }
      return result;
    }

    if ((action == 1) && !down_.empty()) {
      auto result = bound(code, true);
      if (captured && !passed_.empty() && result.command != Command::kReleaseCapture) {
        return {};
      }
      taken_.push_back({code, true});
      return result;
    }

    if ((action == 1) && !captured && !pointing) {
      if (auto result = bound(code, false); result.command != Command::kNone) {
        taken_.push_back({code, false});
        return result;
      }
    }

    return {};
  }

  // Whether a Super key is held.
  bool held() const { return !down_.empty(); }

  // Whether a Super key is held with no other key pressed since the first went down, as a person
  // holds it to see the guide to the keys. Never while a held Super key reached a window, as one
  // pressed while the keyboard is captured does. See services/windows.md, The guide to the keys.
  bool alone() const { return !down_.empty() && passed_.empty() && alone_; }

  // A key, with exactly the modifiers it needs besides Super, the command it gives, and whether it
  // needs Super.
  struct Binding {
    uint16_t code;
    uint8_t modifiers;
    Command command;
    uint32_t argument;
    bool super;
  };

  // In the order they were bound, for listing them.
  const std::vector<Binding> &bindings() const { return bindings_; }

private:
  // Commands a held key would flip back and forth, or repeat, if its repeats gave them too.
  static bool isToggle(Command command) {
    return (command == Command::kFullScreen) || (command == Command::kLauncher) ||
           (command == Command::kClipboard) || (command == Command::kEmoji) ||
           (command == Command::kMenu) || (command == Command::kSettings) ||
           (command == Command::kSelectAll) || (command == Command::kStatus) ||
           (command == Command::kScreenshotScreen) || (command == Command::kScreenshotWindow) ||
           (command == Command::kScreenshotSelection);
  }

  // Keeps `held` to the keys of `kind` that are down.
  static void track(const std::vector<uint16_t> &kind, std::vector<uint16_t> &held, uint16_t code,
                    bool release) {
    if (!std::ranges::contains(kind, code)) {
      return;
    }
    if (release) {
      std::erase(held, code);
    } else if (!std::ranges::contains(held, code)) {
      held.push_back(code);
    }
  }

  // A kept key's command, for the modifiers held now and whether it was pressed with Super.
  Shortcut bound(uint16_t code, bool super) const {
    uint8_t modifiers = (shifts_.empty() ? Modifier::kNone : Modifier::kShift) |
                        (controls_.empty() ? Modifier::kNone : Modifier::kControl) |
                        (alts_.empty() ? Modifier::kNone : Modifier::kAlt);
    for (const auto &binding : bindings_) {
      if (binding.code == code && binding.modifiers == modifiers && binding.super == super) {
        return {false, binding.command, binding.argument};
      }
    }
    bool modifier = std::ranges::contains(shift_, code) || std::ranges::contains(control_, code) ||
                    std::ranges::contains(alt_, code);
    if (super && !modifier && (modifiers == Modifier::kNone || modifiers == Modifier::kShift)) {
      return {false, Command::kChord};
    }
    return {false};
  }

  // A key kept from windows until it is released, and whether Super was held as it was pressed.
  struct Taken {
    uint16_t code;
    bool super;
  };

  std::vector<uint16_t> super_;
  std::vector<uint16_t> shift_;
  std::vector<uint16_t> control_;
  std::vector<uint16_t> alt_;
  std::vector<Binding> bindings_;

  // The Super, Shift, Control and Alt keys held, and the other keys kept. `passed_` is the Super
  // keys held whose press reached a window.
  std::vector<uint16_t> down_;
  std::vector<uint16_t> passed_;
  std::vector<uint16_t> shifts_;
  std::vector<uint16_t> controls_;
  std::vector<uint16_t> alts_;
  std::vector<Taken> taken_;

  // Whether no key but Super has been pressed since a Super key went down with none held.
  bool alone_ = false;
};
} // namespace desktop::compositor

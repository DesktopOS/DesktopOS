/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Desktop shortcut tests
 *   Desktop Core Program
 **********************************************************/
#include "shortcuts.h"

#include <stdio.h>

namespace {

using desktop::compositor::Command;
using desktop::compositor::Modifier;
using desktop::compositor::Shortcuts;

constexpr uint16_t kLeftSuper = 72;
constexpr uint16_t kRightSuper = 73;
constexpr uint16_t kA = 1;
constexpr uint16_t kB = 2;
constexpr uint16_t kC = 3;
constexpr uint16_t kX = 24;
constexpr uint16_t kV = 22;
constexpr uint16_t kShift = 52;
constexpr uint16_t kRightShift = 53;
constexpr uint16_t kControl = 55;
constexpr uint16_t kAlt = 57;
constexpr uint16_t kTwo = 29;
constexpr uint16_t kLeft = 62;
constexpr uint16_t kRight = 63;
constexpr uint16_t kPageDown = 69;
constexpr uint16_t kEnter = 42;
constexpr uint16_t kEscape = 59;
constexpr uint16_t kSpace = 43;
constexpr uint16_t kF23 = 98;
constexpr uint16_t kM = 13;
constexpr uint16_t kComma = 45;
constexpr uint16_t kLauncherKey = 127;

constexpr uint8_t kRelease = 0;
constexpr uint8_t kPress = 1;
constexpr uint8_t kRepeat = 2;

int failures = 0;

void expect(const char *what, Shortcuts &shortcuts, uint16_t code, uint8_t action, bool passes) {
  if (shortcuts.take(code, action).pass != passes) {
    printf("%s: key %u action %u %s, but should not\n", what, code, action,
           passes ? "was kept" : "passed");
    ++failures;
  }
}

void command(const char *what, Shortcuts &shortcuts, uint16_t code, uint8_t action, Command wanted,
             bool captured = false) {
  auto got = shortcuts.take(code, action, captured);
  if (got.command != wanted || got.pass) {
    printf("%s: key %u action %u gave command %d%s, not %d\n", what, code, action,
           static_cast<int>(got.command), got.pass ? " and passed" : "", static_cast<int>(wanted));
    ++failures;
  }
}

Shortcuts make() {
  Shortcuts shortcuts({kLeftSuper, kRightSuper}, {kShift, kRightShift}, {kControl}, {kAlt});
  shortcuts.bind(kEnter, Modifier::kNone, Command::kFullScreen);
  shortcuts.bind(kC, Modifier::kNone, Command::kCopy);
  shortcuts.bind(kX, Modifier::kNone, Command::kCut);
  shortcuts.bind(kV, Modifier::kNone, Command::kPaste);
  shortcuts.bind(kA, Modifier::kNone, Command::kSelectAll);
  shortcuts.bind(kPageDown, Modifier::kNone, Command::kNextTab);
  shortcuts.bind(kLeft, Modifier::kShift, Command::kMoveLeft);
  shortcuts.bind(kLeft, Modifier::kControl, Command::kPreviousWorkspace);
  shortcuts.bindWithoutSuper(kRight, Modifier::kControl, Command::kNextWorkspace);
  shortcuts.bind(kLeft, Modifier::kShift | Modifier::kControl, Command::kCarryToPreviousWorkspace);
  shortcuts.bind(kLeft, Modifier::kAlt, Command::kWorkspaceToLeft);
  shortcuts.bind(kTwo, Modifier::kNone, Command::kShowWorkspace, 1);
  shortcuts.bind(kTwo, Modifier::kAlt, Command::kScreenshotWindow);
  shortcuts.bind(kEscape, Modifier::kNone, Command::kReleaseCapture);
  shortcuts.bind(kSpace, Modifier::kNone, Command::kLauncher);
  shortcuts.bind(kF23, Modifier::kShift, Command::kLauncher);
  shortcuts.bindWithoutSuper(kLauncherKey, Modifier::kNone, Command::kLauncher);
  shortcuts.bind(kM, Modifier::kNone, Command::kMenu);
  shortcuts.bind(kComma, Modifier::kNone, Command::kSettings);
  return shortcuts;
}
} // namespace

int main() {
  {
    auto shortcuts = make();
    expect("a key alone reaches windows", shortcuts, kB, kPress, true);
    expect("a key alone reaches windows", shortcuts, kB, kRepeat, true);
    expect("a key alone reaches windows", shortcuts, kB, kRelease, true);
  }
  {
    auto shortcuts = make();
    expect("Super is kept", shortcuts, kLeftSuper, kPress, false);
    expect("a key under Super is kept", shortcuts, kB, kPress, false);
    expect("its repeat is kept", shortcuts, kB, kRepeat, false);
    expect("its release is kept", shortcuts, kB, kRelease, false);
    expect("Super's release is kept", shortcuts, kLeftSuper, kRelease, false);
    expect("a key after Super reaches windows", shortcuts, kB, kPress, true);
  }
  {
    auto shortcuts = make();
    expect("Super is kept", shortcuts, kRightSuper, kPress, false);
    expect("a key under Super is kept", shortcuts, kB, kPress, false);
    expect("Super can come up first", shortcuts, kRightSuper, kRelease, false);
    expect("the key's release is still kept", shortcuts, kB, kRelease, false);
  }
  {
    auto shortcuts = make();
    expect("a key held before Super reaches windows", shortcuts, kShift, kPress, true);
    expect("Super is kept", shortcuts, kLeftSuper, kPress, false);
    expect("the held key's repeat reaches windows", shortcuts, kShift, kRepeat, true);
    expect("the held key's release reaches windows", shortcuts, kShift, kRelease, true);
  }
  {
    auto shortcuts = make();
    shortcuts.take(kLeftSuper, kPress);
    shortcuts.take(kRightSuper, kPress);
    shortcuts.take(kLeftSuper, kRelease);
    if (!shortcuts.held()) {
      printf("one Super key up with the other down should still be held\n");
      ++failures;
    }
    shortcuts.take(kRightSuper, kRelease);
    if (shortcuts.held()) {
      printf("both Super keys up should not be held\n");
      ++failures;
    }
  }
  {
    auto shortcuts = make();
    expect("a bound key alone is typed", shortcuts, kPageDown, kPress, true);
    shortcuts.take(kPageDown, kRelease);
    shortcuts.take(kLeftSuper, kPress);
    command("a bound key under Super", shortcuts, kPageDown, kPress, Command::kNextTab);
    command("and again as it repeats", shortcuts, kPageDown, kRepeat, Command::kNextTab);
    command("but not as it comes up", shortcuts, kPageDown, kRelease, Command::kNone);
    command("an unbound key is the window's chord", shortcuts, kB, kPress, Command::kChord);
    command("again as it repeats", shortcuts, kB, kRepeat, Command::kChord);
    command("but not as it comes up", shortcuts, kB, kRelease, Command::kNone);
    command("a key bound with Shift needs it", shortcuts, kLeft, kPress, Command::kChord);
    shortcuts.take(kLeft, kRelease);
    command("Shift under Super is kept", shortcuts, kRightShift, kPress, Command::kNone);
    command("and then the key gives its command", shortcuts, kLeft, kPress, Command::kMoveLeft);
    command("one bound without Shift does not", shortcuts, kPageDown, kPress, Command::kChord);
    shortcuts.take(kPageDown, kRelease);
    command("Control under Super is no chord", shortcuts, kControl, kPress, Command::kNone);
    command("nor is a key with both", shortcuts, kB, kPress, Command::kNone);
  }
  {
    // A key bound without Super is kept from windows, and Control, which they saw, is not.
    auto shortcuts = make();
    expect("the key alone reaches windows", shortcuts, kRight, kPress, true);
    shortcuts.take(kRight, kRelease);
    expect("Control reaches windows", shortcuts, kControl, kPress, true);
    command("Control with it gives its command", shortcuts, kRight, kPress,
            Command::kNextWorkspace);
    command("and again as it repeats", shortcuts, kRight, kRepeat, Command::kNextWorkspace);
    expect("Control's release reaches windows", shortcuts, kControl, kRelease, true);
    command("its repeats without Control do nothing", shortcuts, kRight, kRepeat, Command::kNone);
    command("and its release stays", shortcuts, kRight, kRelease, Command::kNone);
    shortcuts.take(kControl, kPress);
    shortcuts.take(kShift, kPress);
    expect("with Shift too it reaches windows", shortcuts, kRight, kPress, true);
    expect("and so does its release", shortcuts, kRight, kRelease, true);
    shortcuts.take(kShift, kRelease);
    expect("another key with Control reaches windows", shortcuts, kB, kPress, true);
    shortcuts.take(kB, kRelease);
    for (auto [keyboard, pointer] : {std::pair{true, false}, {false, true}}) {
      if (!shortcuts.take(kRight, kPress, keyboard, pointer).pass ||
          !shortcuts.take(kRight, kRelease, keyboard, pointer).pass) {
        printf("a window that captured the %s should have the keys bound without Super\n",
               keyboard ? "keyboard" : "pointer");
        ++failures;
      }
    }
  }
  {
    auto shortcuts = make();
    expect("Shift held first reaches windows", shortcuts, kShift, kPress, true);
    shortcuts.take(kLeftSuper, kPress);
    command("and still counts", shortcuts, kLeft, kPress, Command::kMoveLeft);
  }
  {
    auto shortcuts = make();
    shortcuts.take(kLeftSuper, kPress);
    auto two = shortcuts.take(kTwo, kPress);
    if (two.pass || two.command != Command::kShowWorkspace || two.argument != 1) {
      printf("a bound key should give the argument it was bound with\n");
      ++failures;
    }
    expect("Control under Super is kept", shortcuts, kControl, kPress, false);
    command("a key bound with Control needs it", shortcuts, kLeft, kPress,
            Command::kPreviousWorkspace);
    shortcuts.take(kLeft, kRelease);
    shortcuts.take(kShift, kPress);
    command("and with Shift too, both", shortcuts, kLeft, kPress,
            Command::kCarryToPreviousWorkspace);
    shortcuts.take(kLeft, kRelease);
    shortcuts.take(kControl, kRelease);
    command("Shift alone gives Shift's", shortcuts, kLeft, kPress, Command::kMoveLeft);
    shortcuts.take(kLeft, kRelease);
    shortcuts.take(kShift, kRelease);
    shortcuts.take(kAlt, kPress);
    command("a key bound with Alt needs it", shortcuts, kLeft, kPress, Command::kWorkspaceToLeft);
    shortcuts.take(kLeft, kRelease);
    shortcuts.take(kShift, kPress);
    command("and nothing more", shortcuts, kLeft, kPress, Command::kNone);
  }
  {
    auto shortcuts = make();
    expect("Enter alone reaches the app", shortcuts, kEnter, kPress, true);
    shortcuts.take(kEnter, kRelease);
    shortcuts.take(kLeftSuper, kPress);
    command("Super+Enter toggles fullscreen", shortcuts, kEnter, kPress, Command::kFullScreen);
    command("holding the chord does not toggle again", shortcuts, kEnter, kRepeat, Command::kNone);
    shortcuts.take(kLeftSuper, kRelease);
    command("Enter release remains consumed", shortcuts, kEnter, kRelease, Command::kNone);
    shortcuts.take(kLeftSuper, kPress);
    command("pressing again toggles back", shortcuts, kEnter, kPress, Command::kFullScreen);
  }
  {
    auto shortcuts = make();
    shortcuts.take(kLeftSuper, kPress);
    command("Super+Space asks for the launcher", shortcuts, kSpace, kPress, Command::kLauncher);
    command("holding Super+Space does not close it again", shortcuts, kSpace, kRepeat,
            Command::kNone);
    command("Space release remains consumed", shortcuts, kSpace, kRelease, Command::kNone);
  }
  {
    // A Copilot key sends Super, Shift and F23.
    auto shortcuts = make();
    expect("the Copilot key's Super is kept", shortcuts, kLeftSuper, kPress, false);
    expect("and its Shift", shortcuts, kShift, kPress, false);
    command("the Copilot key asks for the launcher", shortcuts, kF23, kPress, Command::kLauncher);
    command("holding it does not close it again", shortcuts, kF23, kRepeat, Command::kNone);
    expect("its F23 release is kept", shortcuts, kF23, kRelease, false);
    expect("and its Shift release", shortcuts, kShift, kRelease, false);
    expect("and its Super release", shortcuts, kLeftSuper, kRelease, false);
    expect("F23 alone reaches windows", shortcuts, kF23, kPress, true);
  }
  {
    auto shortcuts = make();
    command("a launcher key asks for the launcher", shortcuts, kLauncherKey, kPress,
            Command::kLauncher);
    expect("and no window hears it", shortcuts, kLauncherKey, kRelease, false);
  }
  {
    auto shortcuts = make();
    shortcuts.take(kLeftSuper, kPress);
    shortcuts.take(kAlt, kPress);
    command("Super+Alt+2 takes a screenshot", shortcuts, kTwo, kPress, Command::kScreenshotWindow);
    command("and only one while it is held", shortcuts, kTwo, kRepeat, Command::kNone);
    command("and its release does nothing", shortcuts, kTwo, kRelease, Command::kNone);
    shortcuts.take(kAlt, kRelease);
    command("without Alt it shows a workspace", shortcuts, kTwo, kPress, Command::kShowWorkspace);
  }
  for (auto [code, wanted] :
       {std::pair{kM, Command::kMenu}, {kComma, Command::kSettings}, {kA, Command::kSelectAll}}) {
    auto shortcuts = make();
    expect("the key alone reaches the app", shortcuts, code, kPress, true);
    shortcuts.take(code, kRelease);
    shortcuts.take(kLeftSuper, kPress);
    command("Super with it asks the window", shortcuts, code, kPress, wanted);
    command("holding it does not ask again", shortcuts, code, kRepeat, Command::kNone);
    command("its release remains consumed", shortcuts, code, kRelease, Command::kNone);
  }
  for (auto super : {kLeftSuper, kRightSuper}) {
    for (auto [code, wanted] :
         {std::pair{kC, Command::kCopy}, {kX, Command::kCut}, {kV, Command::kPaste}}) {
      auto shortcuts = make();
      expect("editing key without Super reaches windows", shortcuts, code, kPress, true);
      shortcuts.take(code, kRelease);
      shortcuts.take(super, kPress);
      command("Super editing chord gives a window request", shortcuts, code, kPress, wanted);
      command("held editing chord repeats its request", shortcuts, code, kRepeat, wanted);
      expect("Super may come up before the editing key", shortcuts, super, kRelease, false);
      command("editing key release does not repeat the request", shortcuts, code, kRelease,
              Command::kNone);
      expect("typing resumes without Super", shortcuts, code, kPress, true);
      shortcuts.take(code, kRelease);
      shortcuts.take(kControl, kPress);
      expect("Control editing chord remains ordinary input", shortcuts, code, kPress, true);
      shortcuts.take(code, kRelease);
      shortcuts.take(super, kPress);
      command("extra Control does not match the Super editing chord", shortcuts, code, kPress,
              Command::kNone);
    }
  }
  {
    // A captured keyboard: Super and its chords reach the window, except the release.
    auto shortcuts = make();
    auto captured = [&](const char *what, uint16_t code, uint8_t action, bool passes) {
      if (shortcuts.take(code, action, true).pass != passes) {
        printf("%s: key %u action %u %s while captured\n", what, code, action,
               passes ? "was kept" : "passed");
        ++failures;
      }
    };
    captured("Super reaches a capturing window", kLeftSuper, kPress, true);
    captured("so do its chords", kC, kPress, true);
    captured("and their repeats", kC, kRepeat, true);
    captured("and releases", kC, kRelease, true);
    captured("bound chords too", kPageDown, kPress, true);
    captured("bound chords too", kPageDown, kRelease, true);
    command("Super+Escape still releases capture", shortcuts, kEscape, kPress,
            Command::kReleaseCapture, true);
    // Capture has ended; Escape's release and Super's go where their presses went.
    expect("the releasing key's release stays", shortcuts, kEscape, kRelease, false);
    command("chords are the compositor's again", shortcuts, kC, kPress, Command::kCopy);
    expect("and so is their release", shortcuts, kC, kRelease, false);
    expect("Super's release reaches the window that saw its press", shortcuts, kLeftSuper, kRelease,
           true);
  }
  {
    auto shortcuts = make();
    shortcuts.take(kLeftSuper, kPress);
    auto kept = shortcuts.take(kC, kPress, true);
    if (kept.pass) {
      printf("a key chorded with Super kept before capture should still be kept\n");
      ++failures;
    }
    shortcuts.take(kC, kRelease, true);
    if (shortcuts.take(kLeftSuper, kRelease, true).pass) {
      printf("a Super kept before capture should be released to no window\n");
      ++failures;
    }
  }
  {
    // Holding Super alone asks for the guide to the keys; any other key under it does not.
    auto shortcuts = make();
    auto alone = [&](const char *what, bool wanted) {
      if (shortcuts.alone() != wanted) {
        printf("%s: Super should%s be held alone\n", what, wanted ? "" : " not");
        ++failures;
      }
    };
    alone("nothing held", false);
    shortcuts.take(kLeftSuper, kPress);
    alone("Super pressed", true);
    shortcuts.take(kLeftSuper, kRepeat);
    alone("Super repeating", true);
    shortcuts.take(kRightSuper, kPress);
    alone("the other Super too", true);
    shortcuts.take(kShift, kPress);
    alone("Shift under Super", false);
    shortcuts.take(kShift, kRelease);
    alone("Shift let go", false);
    shortcuts.take(kRightSuper, kRelease);
    shortcuts.take(kLeftSuper, kRelease);
    alone("Super let go", false);
    shortcuts.take(kLeftSuper, kPress);
    alone("Super pressed again", true);
    shortcuts.take(kM, kPress);
    alone("a shortcut under it", false);
    shortcuts.take(kM, kRelease);
    shortcuts.take(kLeftSuper, kRelease);
    shortcuts.take(kLeftSuper, kPress, true);
    alone("Super passed to a window that captured the keyboard", false);
    shortcuts.take(kLeftSuper, kRelease, true);
    shortcuts.take(kShift, kPress);
    shortcuts.take(kLeftSuper, kPress);
    alone("a key held from before Super", true);
    shortcuts.take(kShift, kRepeat);
    alone("and its repeats", true);
  }
  {
    auto shortcuts = make();
    const auto &bindings = shortcuts.bindings();
    if (bindings.empty() || bindings.front().command != Command::kFullScreen) {
      printf("the bindings should be listed in the order they were made\n");
      ++failures;
    }
  }
  return failures ? 1 : 0;
}

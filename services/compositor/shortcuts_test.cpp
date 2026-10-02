/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Window management shortcut tests
 *   Desktop Core Program
 **********************************************************/
#include "shortcuts.h"

#include <stdio.h>

namespace {

using desktop::compositor::Command;
using desktop::compositor::Shortcuts;

constexpr uint16_t kLeftSuper = 72;
constexpr uint16_t kRightSuper = 73;
constexpr uint16_t kA = 1;
constexpr uint16_t kShift = 52;
constexpr uint16_t kRightShift = 53;
constexpr uint16_t kLeft = 62;
constexpr uint16_t kPageDown = 69;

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

void command(const char *what, Shortcuts &shortcuts, uint16_t code, uint8_t action,
             Command wanted) {
  auto got = shortcuts.take(code, action);
  if (got.command != wanted || got.pass) {
    printf("%s: key %u action %u gave command %d%s, not %d\n", what, code, action,
           static_cast<int>(got.command), got.pass ? " and passed" : "", static_cast<int>(wanted));
    ++failures;
  }
}

Shortcuts make() {
  Shortcuts shortcuts({kLeftSuper, kRightSuper}, {kShift, kRightShift});
  shortcuts.bind(kPageDown, false, Command::kNextTab);
  shortcuts.bind(kLeft, true, Command::kMoveLeft);
  return shortcuts;
}
} // namespace

int main() {
  {
    auto shortcuts = make();
    expect("a key alone reaches windows", shortcuts, kA, kPress, true);
    expect("a key alone reaches windows", shortcuts, kA, kRepeat, true);
    expect("a key alone reaches windows", shortcuts, kA, kRelease, true);
  }
  {
    auto shortcuts = make();
    expect("Super is kept", shortcuts, kLeftSuper, kPress, false);
    expect("a key under Super is kept", shortcuts, kA, kPress, false);
    expect("its repeat is kept", shortcuts, kA, kRepeat, false);
    expect("its release is kept", shortcuts, kA, kRelease, false);
    expect("Super's release is kept", shortcuts, kLeftSuper, kRelease, false);
    expect("a key after Super reaches windows", shortcuts, kA, kPress, true);
  }
  {
    auto shortcuts = make();
    expect("Super is kept", shortcuts, kRightSuper, kPress, false);
    expect("a key under Super is kept", shortcuts, kA, kPress, false);
    expect("Super can come up first", shortcuts, kRightSuper, kRelease, false);
    expect("the key's release is still kept", shortcuts, kA, kRelease, false);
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
    command("an unbound key gives nothing", shortcuts, kA, kPress, Command::kNone);
    command("a key bound with Shift needs it", shortcuts, kLeft, kPress, Command::kNone);
    shortcuts.take(kLeft, kRelease);
    command("Shift under Super is kept", shortcuts, kRightShift, kPress, Command::kNone);
    command("and then the key gives its command", shortcuts, kLeft, kPress, Command::kMoveLeft);
    command("one bound without Shift does not", shortcuts, kPageDown, kPress, Command::kNone);
  }
  {
    auto shortcuts = make();
    expect("Shift held first reaches windows", shortcuts, kShift, kPress, true);
    shortcuts.take(kLeftSuper, kPress);
    command("and still counts", shortcuts, kLeft, kPress, Command::kMoveLeft);
  }
  return failures ? 1 : 0;
}

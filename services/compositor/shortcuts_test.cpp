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

using desktop::compositor::Shortcuts;

constexpr uint16_t kLeftSuper = 72;
constexpr uint16_t kRightSuper = 73;
constexpr uint16_t kA = 1;
constexpr uint16_t kShift = 52;

constexpr uint8_t kRelease = 0;
constexpr uint8_t kPress = 1;
constexpr uint8_t kRepeat = 2;

int failures = 0;

void expect(const char *what, Shortcuts &shortcuts, uint16_t code, uint8_t action, bool passes) {
  if (shortcuts.pass(code, action) != passes) {
    printf("%s: key %u action %u %s, but should not\n", what, code, action,
           passes ? "was kept" : "passed");
    ++failures;
  }
}

Shortcuts make() { return Shortcuts({kLeftSuper, kRightSuper}); }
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
    shortcuts.pass(kLeftSuper, kPress);
    shortcuts.pass(kRightSuper, kPress);
    shortcuts.pass(kLeftSuper, kRelease);
    if (!shortcuts.held()) {
      printf("one Super key up with the other down should still be held\n");
      ++failures;
    }
    shortcuts.pass(kRightSuper, kRelease);
    if (shortcuts.held()) {
      printf("both Super keys up should not be held\n");
      ++failures;
    }
  }
  return failures ? 1 : 0;
}

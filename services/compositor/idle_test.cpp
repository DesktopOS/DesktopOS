/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Idle blanking tests
 *   Desktop Core Program
 **********************************************************/
#include "idle.h"

#include <stdio.h>

// When the screen blanks, and which input waking it reaches windows, are rules, so they are tested
// on the build machine, as the Seat's are.
namespace {

int failures = 0;

void check(const char *what, bool held) {
  if (!held) {
    printf("%s\n", what);
    ++failures;
  }
}

constexpr uint8_t kRelease = 0;
constexpr uint8_t kPress = 1;
constexpr uint8_t kRepeat = 2;
constexpr uint64_t kMinute = 60'000'000;
} // namespace

int main() {
  using desktop::compositor::Idle;

  {
    Idle idle(kMinute, 1000);
    check("the deadline counts from start", idle.deadline() == 1000 + kMinute);
    check("nothing blanks before it", !idle.expire(1000 + kMinute - 1) && !idle.blank());

    idle.touch(5000);
    check("input moves the deadline", idle.deadline() == 5000 + kMinute);
    check("so the old one no longer blanks", !idle.expire(1000 + kMinute));
    check("and the new one does", idle.expire(5000 + kMinute) && idle.blank());
    check("a blank screen has no deadline", !idle.deadline());
    check("and does not blank twice", !idle.expire(5000 + 2 * kMinute));

    check("input wakes it", idle.touch(9000) && !idle.blank());
    check("with a new deadline", idle.deadline() == 9000 + kMinute);
    check("and the next batch is not waking", !idle.touch(9001));
  }

  {
    Idle idle(kMinute, 0);
    check("holding the display changes the deadline", idle.hold(true, 10));
    check("held, nothing blanks", !idle.deadline() && !idle.expire(2 * kMinute) && !idle.blank());
    check("holding again changes nothing", !idle.hold(true, 20));
    idle.touch(3 * kMinute);
    check("input while held sets no deadline", !idle.deadline());
    check("releasing counts from the release, not the last input",
          idle.hold(false, 5 * kMinute) && idle.deadline() == 6 * kMinute &&
              idle.last() == 5 * kMinute);
    check("and blanks after it", idle.expire(6 * kMinute) && idle.blank());
    idle.hold(true, 7 * kMinute);
    check("a hold does not light a blank screen", idle.blank() && idle.touch(8 * kMinute));
    check("a closed lid blanks while held", idle.lid(false, 9 * kMinute) && idle.blank());
  }

  {
    Idle idle(0, 0);
    check("no timeout never blanks", !idle.deadline() && !idle.expire(UINT64_MAX));

    idle.setTimeout(kMinute);
    check("a timeout set later counts from the last input", idle.deadline() == kMinute);
    idle.setTimeout(0);
    check("and clearing it again stops blanking", !idle.expire(kMinute));
  }

  {
    Idle idle(10 * kMinute, 0);
    idle.setTimeout(10 * kMinute, kMinute);
    check("the locked timeout waits for the lock", idle.deadline() == 10 * kMinute);
    idle.lock(true, 5 * kMinute);
    check("locked, it counts from the lock, not the last input",
          idle.deadline() == 6 * kMinute && idle.last() == 0);
    idle.touch(5 * kMinute + 10);
    check("and from input after it", idle.deadline() == 6 * kMinute + 10);
    idle.setTimeout(0, kMinute);
    check("it applies where the screen otherwise stays lit", idle.deadline() == 6 * kMinute + 10);
    idle.setTimeout(kMinute / 2, kMinute);
    check("a shorter ordinary timeout wins", idle.deadline() == 5 * kMinute + 10 + kMinute / 2);
    idle.setTimeout(10 * kMinute, 0);
    check("without one of its own the ordinary applies", idle.deadline() == 15 * kMinute + 10);
    idle.setTimeout(10 * kMinute, kMinute);
    idle.lock(false, 6 * kMinute);
    check("unlocking brings the ordinary timeout back", idle.deadline() == 15 * kMinute + 10);
  }

  {
    Idle idle(kMinute, 0);
    idle.expire(kMinute);

    idle.touch(kMinute + 1);
    check("a press that wakes the screen is kept", !idle.passKey(30, kPress));
    check("as is its repeat", !idle.passKey(30, kRepeat));
    check("a click that wakes it is kept", !idle.passButton(1, kPress));
    check("scrolling that wakes it is kept", !idle.passScroll());
    check("a key held from before is released normally", idle.passKey(42, kRelease));

    idle.touch(kMinute + 2);
    check("the next batch scrolls", idle.passScroll());
    check("and types", idle.passKey(31, kPress));
    check("but the kept key still repeats unseen", !idle.passKey(30, kRepeat));
    check("and is released unseen", !idle.passKey(30, kRelease));
    check("after which it types again", idle.passKey(30, kPress));
    check("the kept click is released unseen", !idle.passButton(1, kRelease));
    check("and the next click lands", idle.passButton(1, kPress));
  }

  {
    Idle idle(kMinute, 0);
    idle.expire(kMinute);
    idle.touch(kMinute + 1);
    check("a tap within the waking batch is kept whole",
          !idle.passKey(30, kPress) && !idle.passKey(30, kRelease));
    idle.touch(kMinute + 2);
    check("leaving nothing held", idle.passKey(30, kPress));
  }

  {
    Idle idle(kMinute, 0);
    check("closing the lid blanks immediately", idle.lid(false, 1) && idle.blank());
    check("a closed lid has no idle deadline", !idle.deadline());
    check("input cannot wake a closed lid", !idle.touch(2) && idle.blank());
    check("closed-lid presses are kept", !idle.passKey(30, kPress));
    check("closed-lid clicks are kept", !idle.passButton(1, kPress));
    check("closed-lid scrolling is kept", !idle.passScroll());
    check("a previously held key can still be released", idle.passKey(42, kRelease));
    check("duplicate closed readings change nothing", !idle.lid(false, 3) && idle.blank());
    idle.setTimeout(0);
    check("disabling the idle timeout leaves the lid blank", idle.blank() && !idle.deadline());
    idle.setTimeout(kMinute);
    check("reopening lights the screen", idle.lid(true, 4) && !idle.blank());
    check("and restarts the countdown", idle.deadline() == 4 + kMinute);
    check("duplicate open readings do not restart it",
          !idle.lid(true, 5) && idle.deadline() == 4 + kMinute);
    idle.touch(6);
    check("the first new press reaches the reopened screen", idle.passKey(31, kPress));
    check("and scrolling reaches it", idle.passScroll());
    check("a key pressed while closed stays suppressed through its repeat",
          !idle.passKey(30, kRepeat));
    check("and its release", !idle.passKey(30, kRelease));
    check("as does a closed-lid click release", !idle.passButton(1, kRelease));
    check("then that key can be pressed normally", idle.passKey(30, kPress));
  }

  {
    Idle idle(0, 0);
    check("closing blanks with the idle timeout disabled", idle.lid(false, 1) && idle.blank());
    check("reopening lights with no idle timeout", idle.lid(true, 2) && !idle.deadline());
    check("a quick reclose blanks again", idle.lid(false, 3) && idle.blank());
    check("and a quick reopen lights again", idle.lid(true, 4) && !idle.blank());
  }

  {
    Idle idle(kMinute, 0);
    idle.expire(kMinute);
    check("closing an idle-blanked screen does not blank twice",
          !idle.lid(false, kMinute + 1) && idle.blank());
    check("input still cannot wake it", !idle.touch(kMinute + 2) && idle.blank());
    check("opening wakes even after idle expiry", idle.lid(true, kMinute + 3) && !idle.blank());
    check("the old deadline cannot immediately reblank", !idle.expire(kMinute + 4));
    check("the new deadline can", idle.expire(2 * kMinute + 3));
    idle.touch(2 * kMinute + 4);
    check("ordinary idle waking still swallows its press", !idle.passKey(30, kPress));
  }

  {
    Idle idle(kMinute, 0);
    idle.expire(kMinute);
    idle.fail();
    check("a display that could not blank is lit without waking", !idle.blank());
    idle.touch(1);
    check("so nothing is kept", idle.passKey(30, kPress));
  }

  // Something that needs a person lights the screen as input would, and the next key is for
  // whatever that shows.
  {
    Idle idle(kMinute, 0);
    check("a lit screen has nothing to light", !idle.light(1));
    check("but its countdown starts over", !idle.expire(kMinute) && idle.expire(kMinute + 1));
    check("a dark one is lit", idle.light(2 * kMinute) && !idle.blank());
    idle.touch(2 * kMinute + 1);
    check("and keeps no press", idle.passKey(30, kPress));
    check("then counts down again", !idle.expire(3 * kMinute) && idle.expire(3 * kMinute + 1));
    idle.lid(false, 4 * kMinute);
    check("a closed lid keeps it dark", !idle.light(4 * kMinute + 1) && idle.blank());
  }

  // Shortly before it goes dark the screen is dimmed, which input ends without being kept.
  {
    constexpr auto kAhead = Idle::kDimAhead;
    Idle idle(kMinute, 0);
    check("a screen in use is not dimmed", !idle.dimmed(1));
    check("the next change is the dimming", idle.due(1) == kMinute - kAhead);
    check("which begins on time",
          !idle.dimmed(kMinute - kAhead - 1) && idle.dimmed(kMinute - kAhead));
    check("then the blanking is next", idle.due(kMinute - kAhead) == kMinute);
    check("input ends it without waking a dark screen", !idle.touch(kMinute - 1));
    check("so its press reaches windows", idle.passKey(30, kPress) && idle.passScroll());
    check("and it is not dimmed",
          !idle.dimmed(kMinute) && idle.due(kMinute) == 2 * kMinute - 1 - kAhead);
    idle.hold(true, kMinute);
    check("a held display is never dimmed", !idle.dimmed(5 * kMinute) && !idle.due(5 * kMinute));
    idle.hold(false, 5 * kMinute);
    check("nor a dark one",
          idle.expire(6 * kMinute) && !idle.dimmed(6 * kMinute) && !idle.due(6 * kMinute));

    idle.setTimeout(8'000'000);
    idle.touch(7 * kMinute);
    check("a short timeout is dimmed for its last quarter",
          idle.due(7 * kMinute) == 7 * kMinute + 6'000'000);
    idle.setTimeout(0);
    check("and none never", !idle.dimmed(9 * kMinute) && !idle.due(9 * kMinute));
  }

  if (failures) {
    printf("%d idle decision(s) were wrong.\n", failures);
    return 1;
  }

  printf("Idle blanking behaved.\n");
  return 0;
}

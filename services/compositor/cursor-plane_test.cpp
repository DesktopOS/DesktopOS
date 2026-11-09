/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The display cursor's tests
 *   Desktop Core Program
 **********************************************************/
#include "cursor-plane.h"

#include <stdio.h>

namespace {

using desktop::compositor::CursorPlane;
using Step = CursorPlane::Step;

int failures = 0;

void check(const char *what, bool held) {
  if (!held) {
    printf("%s\n", what);
    ++failures;
  }
}

// Sends the picture and answers it.
void show(CursorPlane &plane, bool fits = true) {
  plane.sendingImage();
  plane.answered(fits);
}
} // namespace

int main() {
  {
    CursorPlane plane;
    check("nothing is sent before it starts", plane.next() == Step::kNone);
    check("and the Scene draws the cursor", !plane.on());
    plane.start();
    check("a start sends the picture first", plane.next() == Step::kImage);
    check("but the Scene draws until it is answered", !plane.on());
    plane.moved(10, 20, true);
    check("a position waits for the picture", plane.next() == Step::kImage);
    show(plane);
    check("once it is answered the display draws", plane.on());
    check("and it is shown where the cursor is", plane.next() == Step::kMove);
    auto move = plane.sendingMove();
    check("at the position", (move.x == 10) && (move.y == 20) && move.visible);
    check("and nothing is left to send", plane.next() == Step::kNone);
  }

  {
    CursorPlane plane;
    plane.start();
    show(plane);
    plane.moved(1, 1, true);
    (void)plane.sendingMove();
    plane.moved(2, 2, true);
    plane.moved(3, 3, true);
    auto move = plane.sendingMove();
    check("a burst of moves sends the newest", (move.x == 3) && (move.y == 3));
    check("and then it is settled", plane.next() == Step::kNone);

    // Moved back to where it last was told: nothing to say.
    plane.moved(3, 3, true);
    check("no move is sent for the same place", plane.next() == Step::kNone);

    plane.moved(3, 3, false);
    check("hiding is sent", plane.next() == Step::kMove);
    check("as hidden", !plane.sendingMove().visible);
    plane.moved(30, 30, false);
    check("moving hidden sends nothing", plane.next() == Step::kNone);
    plane.moved(30, 30, true);
    check("showing again sends the new place", plane.next() == Step::kMove);
    move = plane.sendingMove();
    check("there", (move.x == 30) && move.visible);
  }

  {
    CursorPlane plane;
    plane.start();
    show(plane);
    plane.moved(5, 5, true);
    (void)plane.sendingMove();

    plane.imageChanged();
    check("a new picture is sent", plane.next() == Step::kImage);
    check("and the display still draws the old one meanwhile", plane.on());

    // Too large for the display: the Scene draws it, and the display hides what it showed.
    show(plane, false);
    check("the Scene draws one that does not fit", !plane.on());
    check("and the display is told to hide", plane.next() == Step::kMove);
    check("hidden", !plane.sendingMove().visible);

    plane.imageChanged();
    show(plane);
    check("the next picture tries the display again", plane.on());
    check("and shows it", plane.next() == Step::kMove);
    check("visible", plane.sendingMove().visible);
  }

  {
    CursorPlane plane;
    plane.start();
    show(plane);
    plane.stop();
    check("stopped, the Scene draws", !plane.on());
    check("and nothing is sent", plane.next() == Step::kNone);
    plane.imageChanged();
    plane.moved(9, 9, true);
    check("whatever changes", plane.next() == Step::kNone);
  }

  if (failures) {
    printf("%d cursor plane checks failed\n", failures);
    return 1;
  }
  printf("cursor plane checks passed\n");
  return 0;
}

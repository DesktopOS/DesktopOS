/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Screenshot selection tests
 *   Desktop Core Program
 **********************************************************/
#include "selection.h"

#include <stdio.h>

namespace {

using desktop::compositor::Selection;
using desktop::window::Rectangle;

int failures = 0;

void check(const char *what, bool held) {
  if (!held) {
    printf("%s\n", what);
    ++failures;
  }
}

} // namespace

int main() {
  Selection selection;
  check("nothing is selected before a press", !selection.pressed() && selection.area().empty());
  check("nor by moving", !selection.move(5, 5) && selection.area().empty());

  selection.press(2, 100, 80, 10, 20);
  check("a press starts one on its output", selection.pressed() && selection.output() == 2);
  check("which a click leaves empty", selection.area().empty());
  check("moving selects", selection.move(14, 22));
  check("both corners included", selection.area() == Rectangle{10, 20, 5, 3});
  check("staying put changes nothing", !selection.move(14, 22));

  check("the other way from the press", selection.move(8, 15));
  check("the pressed corner stays in it", selection.area() == Rectangle{8, 15, 3, 6});
  check("a row of pixels is a selection", selection.move(12, 20));
  check("one pixel high", selection.area() == Rectangle{10, 20, 3, 1});

  check("past the right and bottom", selection.move(500, 500));
  check("it stops at the output's last pixels", selection.area() == Rectangle{10, 20, 90, 60});
  check("past the left and top", selection.move(-7, -3));
  check("it stops at the first", selection.area() == Rectangle{0, 0, 11, 21});
  check("farther past changes nothing", !selection.move(-70, -30));

  selection.move(10, 20);
  check("back at the press is no selection", selection.area().empty());

  selection.press(0, 0, 0, 3, 3);
  check("an output of no size takes no press", !selection.pressed());

  if (failures) {
    printf("%d selection(s) were wrong.\n", failures);
    return 1;
  }
  printf("Selecting behaved.\n");
  return 0;
}

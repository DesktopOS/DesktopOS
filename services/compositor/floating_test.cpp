/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Floating window tests
 *   Desktop Core Program
 **********************************************************/
#include "floating.h"

#include <stdio.h>
#include <vector>

namespace {

using desktop::compositor::Floating;
using desktop::compositor::Frame;
using desktop::compositor::Part;
using desktop::compositor::Rectangle;

int failures = 0;

void check(const char *what, const Rectangle &got, const Rectangle &wanted) {
  if (got != wanted) {
    printf("%s: expected %ux%u at %u,%u, got %ux%u at %u,%u\n", what, wanted.width, wanted.height,
           wanted.x, wanted.y, got.width, got.height, got.x, got.y);
    ++failures;
  }
}

void check(const char *what, bool got) {
  if (!got) {
    printf("%s\n", what);
    ++failures;
  }
}
} // namespace

int main() {
  // Windows go where they are put, on top of those before them, and stay inside.
  {
    Floating floating;
    floating.resize(1000, 800);
    floating.add(1, {100, 100, 400, 300});
    floating.add(2, {900, 700, 400, 300});
    check("a window goes where it is put", floating.areaOf(1), {100, 100, 400, 300});
    check("one put past the edge is moved back", floating.areaOf(2), {600, 500, 400, 300});
    check("in the order they came", floating.order() == std::vector<uint32_t>{1, 2});
    check("and is held", floating.holds(2));
    check("a window not held has no area", floating.areaOf(9).empty());

    floating.add(1, {0, 0, 300, 300});
    check("adding a window twice changes nothing", floating.areaOf(1), {100, 100, 400, 300});

    floating.add(3, {0, 0, 2000, 50});
    check("one too large is shrunk to fit, but no smaller than a frame", floating.areaOf(3),
          {0, 0, 1000, Frame::kMinimumHeight});

    check("raising one puts it on top", floating.raise(1));
    check("passing the others in order", floating.order() == std::vector<uint32_t>{2, 3, 1});
    check("raising the top one changes nothing", !floating.raise(1));
    check("nor does raising one not held", !floating.raise(9));

    floating.remove(2);
    check("a removed window is gone", !floating.holds(2));
    check("from the order", floating.order() == std::vector<uint32_t>{3, 1});
  }

  // Moving holds a window inside, and a smaller area holds every window again.
  {
    Floating floating;
    floating.resize(1000, 800);
    floating.add(1, {100, 100, 400, 300});
    floating.move(1, 300, 200);
    check("a window moves", floating.areaOf(1), {300, 200, 400, 300});
    floating.move(1, -40, 900);
    check("but not out of the area", floating.areaOf(1), {0, 500, 400, 300});

    floating.reshape(1, {700, 0, 500, 200});
    check("a new area is held too", floating.areaOf(1), {500, 0, 500, 200});
    floating.reshape(1, {0, 500, 400, 300});

    floating.resize(600, 400);
    check("a smaller area holds it", floating.areaOf(1), {0, 100, 400, 300});
    floating.resize(300, 100);
    check("shrinking it if it must", floating.areaOf(1), {0, 0, 300, 100});
  }

  // Every edge stretches; the edge opposite stays, and the frame keeps its minimum.
  {
    Floating floating;
    floating.resize(1000, 800);
    floating.add(1, {100, 100, 400, 300});

    floating.stretch(1, Part::kRight, 700, 0);
    check("the right edge", floating.areaOf(1), {100, 100, 600, 300});
    floating.stretch(1, Part::kTopLeft, 50, 20);
    check("a corner moves two edges", floating.areaOf(1), {50, 20, 650, 380});
    floating.stretch(1, Part::kLeft, 690, 0);
    check("an edge stops at the minimum", floating.areaOf(1),
          {700 - Frame::kMinimumWidth, 20, Frame::kMinimumWidth, 380});
    floating.stretch(1, Part::kBottom, 0, 5000);
    check("and at the area's edge", floating.areaOf(1).bottom() == 800);
    floating.stretch(1, Part::kCaption, 0, 0);
    check("a caption stretches nothing", floating.areaOf(1).bottom() == 800);
  }

  // A modeless dialog goes beside its parent, where it covers least of it.
  {
    using desktop::compositor::besideArea;
    check("right of a parent where there is room",
          besideArea({100, 100, 300, 200}, 200, 100, 1000, 800, 8), {408, 150, 200, 100});
    check("left where the right has none", besideArea({600, 100, 300, 200}, 200, 100, 1000, 800, 8),
          {392, 150, 200, 100});
    check("toward the side with more room where neither has it",
          besideArea({200, 300, 600, 400}, 500, 300, 1200, 800, 8), {700, 350, 500, 300});
    check("or the left when that has more",
          besideArea({400, 300, 600, 400}, 500, 300, 1200, 800, 8), {0, 350, 500, 300});
    check("held inside the area down", besideArea({100, 700, 300, 100}, 200, 300, 1000, 800, 8),
          {408, 500, 200, 300});
    check("and shrunk to it", besideArea({0, 0, 1000, 800}, 2000, 1000, 1000, 800, 8),
          {0, 0, 1000, 800});
  }

  if (failures) {
    printf("%d floating placement(s) were wrong.\n", failures);
    return 1;
  }

  printf("Floating windows behaved.\n");
  return 0;
}

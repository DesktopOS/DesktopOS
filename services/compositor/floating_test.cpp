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
    printf("%s: expected %ux%u at %d,%d, got %ux%u at %d,%d\n", what, wanted.width, wanted.height,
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

  // Moving keeps a window within reach: partly past any edge but the top, with its caption and
  // kReach of its width still inside.
  {
    constexpr int32_t kCaption = Frame::kRing * Frame::kRings + Frame::kCaptionHeight;
    constexpr int32_t kReach = Floating::kReach;
    Floating floating;
    floating.resize(1000, 800);
    floating.add(1, {100, 100, 400, 300});
    floating.move(1, 300, 200);
    check("a window moves", floating.areaOf(1), {300, 200, 400, 300});
    floating.move(1, -250, 100);
    check("partly past the left edge", floating.areaOf(1), {-250, 100, 400, 300});
    floating.move(1, -1000, 100);
    check("but no further than leaves it within reach", floating.areaOf(1),
          {kReach - 400, 100, 400, 300});
    floating.move(1, 2000, 100);
    check("and so past the right", floating.areaOf(1), {1000 - kReach, 100, 400, 300});
    floating.move(1, 0, 2000);
    check("its caption stays above the bottom", floating.areaOf(1), {0, 800 - kCaption, 400, 300});
    floating.move(1, 0, -50);
    check("and never goes above the top", floating.areaOf(1), {0, 0, 400, 300});
  }

  // A new area, or a smaller floating area, holds a window inside along an axis it was inside
  // along, and keeps one a person moved partly past an edge where it is, within reach.
  {
    Floating floating;
    floating.resize(1000, 800);
    floating.add(1, {300, 200, 400, 300});
    floating.reshape(1, {700, 0, 500, 200});
    check("a new area is held inside", floating.areaOf(1), {500, 0, 500, 200});

    floating.move(1, -100, 100);
    floating.reshape(1, {-150, 100, 500, 300});
    check("unless it was past the edge", floating.areaOf(1), {-150, 100, 500, 300});
    floating.reshape(1, {-150, 600, 500, 300});
    check("along that axis alone", floating.areaOf(1), {-150, 500, 500, 300});

    floating.reshape(1, {0, 500, 400, 300});
    floating.resize(600, 400);
    check("a smaller area holds it", floating.areaOf(1), {0, 100, 400, 300});
    floating.resize(300, 100);
    check("shrinking it if it must", floating.areaOf(1), {0, 0, 300, 100});

    floating.resize(1000, 800);
    floating.reshape(1, {0, 100, 400, 300});
    floating.move(1, 800, 100);
    floating.resize(600, 400);
    check("one partly past an edge stays past it, within reach", floating.areaOf(1),
          {600 - static_cast<int32_t>(Floating::kReach), 100, 400, 300});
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

  // A window partly past an edge keeps that edge where it is as the others stretch, and is no
  // wider than the area.
  {
    Floating floating;
    floating.resize(1000, 800);
    floating.add(1, {0, 100, 400, 300});
    floating.move(1, -100, 100);
    floating.stretch(1, Part::kRight, 2000, 0);
    check("the edge inside stops where the window would be wider than the area", floating.areaOf(1),
          {-100, 100, 1000, 300});
    floating.stretch(1, Part::kLeft, 50, 0);
    check("and the edge past it can be brought back", floating.areaOf(1), {50, 100, 850, 300});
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

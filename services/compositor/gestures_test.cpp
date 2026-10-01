/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Touchpad gesture tests
 **********************************************************/
#include "gestures.h"

#include <cassert>
#include <cmath>
#include <cstdint>

using namespace desktop::compositor;

namespace {
// The HP EliteBook 745 G6's touchpad: 1274 x 673 units over 106 x 56 mm.
const TouchSurface kSurface = {
    .width = 1274, .height = 673, .widthMicrometers = 106000, .heightMicrometers = 56000};

constexpr uint64_t kInterval = 7100; // the device's frame interval, in microseconds

int32_t unitsX(double millimeters) {
  return static_cast<int32_t>(std::lround(millimeters * 1274 / 106));
}
int32_t unitsY(double millimeters) {
  return static_cast<int32_t>(std::lround(millimeters * 673 / 56));
}

TouchContact finger(uint32_t identifier, double x, double y, bool touching = true) {
  return {.identifier = identifier,
          .x = unitsX(x),
          .y = unitsY(y),
          .touching = touching,
          .finger = true};
}

// Feeds frames and sums what they produce.
struct Run {
  Gestures gestures;
  uint64_t time = 1000000;
  GestureOutput total;

  explicit Run(GestureSettings settings = {}) : gestures(kSurface, settings) {}

  void feed(std::vector<TouchContact> contacts, bool button = false) {
    time += kInterval;
    auto output = gestures.frame({.time = time, .contacts = std::move(contacts), .button = button});
    total.dx += output.dx;
    total.dy += output.dy;
    total.scrollVertical += output.scrollVertical;
    total.scrollHorizontal += output.scrollHorizontal;
    total.buttons.insert(total.buttons.end(), output.buttons.begin(), output.buttons.end());
  }
};

// One finger moving slowly moves the pointer at the slow gain, four pixels a millimeter.
void testSlowMotion() {
  Run run;
  for (int step = 0; step <= 70; ++step) {
    run.feed({finger(1, 20 + step * 0.143, 30)});
  }
  run.feed({finger(1, 30, 30, false)});

  assert(std::abs(run.total.dx - 40) <= 1);
  assert(run.total.dy == 0);
  assert(run.total.buttons.empty());
  assert(!run.total.scrollVertical);
}

// A quick stroke goes further than a slow one over the same distance.
void testAcceleration() {
  Run slow;
  for (int step = 0; step <= 70; ++step) {
    slow.feed({finger(1, 20 + step * 0.4, 30)});
  }

  Run fast;
  for (int step = 0; step <= 7; ++step) {
    fast.feed({finger(1, 20 + step * 4.0, 30)});
  }

  assert(fast.total.dx > 2 * slow.total.dx);
}

void testTap() {
  Run run;
  run.feed({finger(1, 50, 30)});
  run.feed({finger(1, 50.2, 30)});
  run.feed({finger(1, 50.2, 30, false)});

  assert(run.total.buttons.size() == 2);
  assert((run.total.buttons[0] == std::make_pair<uint16_t, uint8_t>(1, 1)));
  assert((run.total.buttons[1] == std::make_pair<uint16_t, uint8_t>(1, 0)));
  assert(!run.total.dx && !run.total.dy);
}

void testTwoFingerTap() {
  Run run;
  run.feed({finger(1, 40, 30), finger(2, 60, 30)});
  run.feed({finger(1, 40, 30, false), finger(2, 60, 30)});
  run.feed({finger(2, 60, 30, false)});

  assert(run.total.buttons.size() == 2);
  assert(run.total.buttons[0].first == 2);
}

// A touch held too long, or one that moved, is not a tap.
void testNotTaps() {
  Run held;
  held.feed({finger(1, 50, 30)});
  for (int i = 0; i < 40; ++i) {
    held.feed({finger(1, 50, 30)});
  }
  held.feed({finger(1, 50, 30, false)});
  assert(held.total.buttons.empty());

  GestureSettings off;
  off.tapToClick = false;
  Run disabled(off);
  disabled.feed({finger(1, 50, 30)});
  disabled.feed({finger(1, 50, 30, false)});
  assert(disabled.total.buttons.empty());
}

// Two fingers moving toward the user scroll up with natural scrolling, a detent every 3 mm, and
// move nothing. Scrolling is in 120ths of a detent, so 9.45 mm is three detents and a sixth, give
// or take the device's units, which are about a twelfth of a millimeter.
void testScroll() {
  Run run;
  for (int step = 0; step <= 63; ++step) {
    run.feed({finger(1, 40, 10 + step * 0.15), finger(2, 60, 10 + step * 0.15)});
  }
  run.feed({finger(1, 40, 19.45, false), finger(2, 60, 19.45, false)});

  assert(std::abs(run.total.scrollVertical - 378) <= 6);
  assert(!run.total.scrollHorizontal);
  assert(!run.total.dx && !run.total.dy);
  assert(run.total.buttons.empty());
  assert(!run.gestures.coasting());

  GestureSettings traditional;
  traditional.naturalScrolling = false;
  Run wheel(traditional);
  for (int step = 0; step <= 63; ++step) {
    wheel.feed({finger(1, 40, 10 + step * 0.15), finger(2, 60, 10 + step * 0.15)});
  }
  assert(std::abs(wheel.total.scrollVertical + 378) <= 6);
}

// Scrolling is reported every frame the fingers move, not held back until a whole detent: a
// movement of a fifth of a millimeter scrolls about eight 120ths.
void testSmoothScroll() {
  Run run;
  run.feed({finger(1, 40, 10), finger(2, 60, 10)});
  run.feed({finger(1, 40, 10), finger(2, 60, 10)});
  auto before = run.total.scrollVertical;
  run.feed({finger(1, 40, 10.2), finger(2, 60, 10.2)});
  assert(run.total.scrollVertical - before >= 7);
}

// Lifting two fingers one at a time after scrolling does not move the pointer with the last.
void testScrollLiftsOneByOne() {
  Run run;
  for (int step = 0; step <= 20; ++step) {
    run.feed({finger(1, 40, 10 + step * 0.15), finger(2, 60, 10 + step * 0.15)});
  }
  run.feed({finger(1, 40, 13, false), finger(2, 60, 13)});
  run.feed({finger(2, 61, 14)});
  run.feed({finger(2, 61, 14, false)});
  assert(!run.total.dx && !run.total.dy);
}

// A flick keeps scrolling in the same direction after the fingers lift, then stops.
void testCoasting() {
  Run run;
  for (int step = 0; step <= 10; ++step) {
    run.feed({finger(1, 40, 10 + step * 1.5), finger(2, 60, 10 + step * 1.5)});
  }
  auto scrolled = run.total.scrollVertical;
  run.feed({finger(1, 40, 25, false), finger(2, 60, 25, false)});
  assert(run.gestures.coasting());

  int32_t coasted = 0;
  uint64_t now = 5000000;
  for (int step = 0; step < 1000 && run.gestures.coasting(); ++step) {
    now += 16000;
    coasted += run.gestures.coast(now).scrollVertical;
  }
  assert(!run.gestures.coasting());
  assert(coasted > 0);
  assert(scrolled > 0);

  // A new touch stops it.
  Run again;
  for (int step = 0; step <= 10; ++step) {
    again.feed({finger(1, 40, 10 + step * 1.5), finger(2, 60, 10 + step * 1.5)});
  }
  again.feed({});
  assert(again.gestures.coasting());
  again.feed({finger(3, 50, 30)});
  assert(!again.gestures.coasting());
}

// Pressing a clickpad with one finger is a left click, with two a right click, and the release
// matches the press even if a finger lifted meanwhile.
void testClicks() {
  Run left;
  left.feed({finger(1, 50, 40)});
  left.feed({finger(1, 50, 40)}, true);
  left.feed({finger(1, 50, 40)}, false);
  left.feed({finger(1, 50, 40, false)});
  assert(left.total.buttons.size() == 2);
  assert((left.total.buttons[0] == std::make_pair<uint16_t, uint8_t>(1, 1)));
  assert((left.total.buttons[1] == std::make_pair<uint16_t, uint8_t>(1, 0)));

  Run right;
  right.feed({finger(1, 40, 40), finger(2, 60, 40)});
  right.feed({finger(1, 40, 40), finger(2, 60, 40)}, true);
  right.feed({finger(2, 60, 40)}, true);
  right.feed({finger(2, 60, 40)}, false);
  assert(right.total.buttons.size() == 2);
  assert((right.total.buttons[0] == std::make_pair<uint16_t, uint8_t>(2, 1)));
  assert((right.total.buttons[1] == std::make_pair<uint16_t, uint8_t>(2, 0)));

  // Separate buttons: always the left.
  TouchSurface buttons = kSurface;
  buttons.clickpad = false;
  Gestures pad(buttons, {});
  pad.frame({.time = 1, .contacts = {finger(1, 40, 40), finger(2, 60, 40)}});
  auto pressed =
      pad.frame({.time = 2, .contacts = {finger(1, 40, 40), finger(2, 60, 40)}, .button = true});
  assert(pressed.buttons.size() == 1 && pressed.buttons[0].first == 1);
}

// Dragging with the button held moves the pointer with the finger that moves, not the thumb
// pressing at the bottom, and the press is a left click since the thumb is not a finger.
void testClickDrag() {
  Run run;
  run.feed({finger(1, 50, 50), finger(2, 30, 20)});
  run.feed({finger(1, 50, 50), finger(2, 30, 20)}, true);
  for (int step = 1; step <= 50; ++step) {
    run.feed({finger(1, 50, 50), finger(2, 30 + step * 0.1, 20)}, true);
  }
  run.feed({finger(1, 50, 50), finger(2, 35, 20)}, false);

  assert(std::abs(run.total.dx - 20) <= 1);
  assert(!run.total.scrollVertical);
  assert(run.total.buttons.size() == 2);
  assert((run.total.buttons[0] == std::make_pair<uint16_t, uint8_t>(1, 1)));
}

// A thumb resting along the bottom does not turn one finger's pointing into scrolling, and becomes
// a finger once it moves.
void testRestingThumb() {
  Run run;
  for (int step = 0; step <= 70; ++step) {
    run.feed({finger(1, 50, 52), finger(2, 40 + step * 0.143, 20)});
  }
  assert(std::abs(run.total.dx - 40) <= 1);
  assert(!run.total.scrollVertical);
}

// A contact the device calls a palm moves nothing and does not count as a finger.
void testPalm() {
  Run run;
  TouchContact palm = finger(9, 10, 50);
  palm.finger = false;
  for (int step = 0; step <= 30; ++step) {
    palm.x = unitsX(10 + step * 0.5);
    run.feed({palm});
  }
  assert(!run.total.dx && !run.total.dy && run.total.buttons.empty());

  // With a palm resting, one finger still moves the pointer rather than scrolling.
  Run resting;
  palm.x = unitsX(10);
  for (int step = 0; step <= 70; ++step) {
    resting.feed({palm, finger(1, 40 + step * 0.143, 30)});
  }
  assert(std::abs(resting.total.dx - 40) <= 1);
  assert(!resting.total.scrollVertical);
}

// The scale multiplies the motion, so the pointer crosses the same share of a scaled screen.
void testScale() {
  GestureSettings doubled;
  doubled.scale = 2.0;
  Run run(doubled);
  for (int step = 0; step <= 70; ++step) {
    run.feed({finger(1, 20 + step * 0.143, 30)});
  }
  assert(std::abs(run.total.dx - 80) <= 1);
}

// The speed setting multiplies the motion, and configure applies a change from the next frame.
void testSpeed() {
  GestureSettings slow;
  slow.speed = 0.5;
  Run run(slow);
  for (int step = 0; step <= 70; ++step) {
    run.feed({finger(1, 20 + step * 0.143, 30)});
  }
  assert(std::abs(run.total.dx - 20) <= 1);

  GestureSettings fast;
  fast.speed = 2.0;
  run.gestures.configure(fast);
  run.total = {};
  for (int step = 0; step <= 70; ++step) {
    run.feed({finger(1, 30 + step * 0.143, 30)});
  }
  assert(std::abs(run.total.dx - 80) <= 1);
}
} // namespace

int main() {
  testSlowMotion();
  testAcceleration();
  testTap();
  testTwoFingerTap();
  testNotTaps();
  testScroll();
  testSmoothScroll();
  testScrollLiftsOneByOne();
  testCoasting();
  testClicks();
  testClickDrag();
  testRestingThumb();
  testPalm();
  testScale();
  testSpeed();
  return 0;
}

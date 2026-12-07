/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Touchpad gesture tests
 **********************************************************/
#include "gestures.h"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <vector>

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
  std::vector<int32_t> workspaces;

  // The scroll phases reported, a run of changes or of momentum as one.
  std::vector<ScrollPhase> phases;

  explicit Run(GestureSettings settings = {}) : gestures(kSurface, settings) {}

  void note(const GestureOutput &output) {
    if (output.scrollVertical || output.scrollHorizontal) {
      assert(output.scrollPhase != ScrollPhase::kWheel);
      if (phases.empty() || phases.back() != output.scrollPhase ||
          output.scrollPhase == ScrollPhase::kBegan) {
        phases.push_back(output.scrollPhase);
      }
    }
    phases.insert(phases.end(), output.scrollEnds.begin(), output.scrollEnds.end());
  }

  // Coasts until it stops, returning how far it scrolled.
  int32_t coast() {
    int32_t coasted = 0;
    uint64_t now = 5000000;
    for (int step = 0; step < 1000 && gestures.coasting(); ++step) {
      now += 16000;
      auto output = gestures.coast(now);
      note(output);
      coasted += output.scrollVertical;
    }
    return coasted;
  }

  void feed(std::vector<TouchContact> contacts, bool button = false) {
    time += kInterval;
    auto output = gestures.frame({.time = time, .contacts = std::move(contacts), .button = button});
    note(output);
    total.dx += output.dx;
    total.dy += output.dy;
    total.scrollVertical += output.scrollVertical;
    total.scrollHorizontal += output.scrollHorizontal;
    total.buttons.insert(total.buttons.end(), output.buttons.begin(), output.buttons.end());
    if (output.workspace) {
      assert(!output.empty());
      workspaces.push_back(output.workspace);
    }
  }
};

std::vector<TouchContact> three(double dx = 0, double dy = 0) {
  return {finger(1, 30 + dx, 20 + dy), finger(2, 45 + dx, 25 + dy), finger(3, 60 + dx, 30 + dy)};
}

// A swipe switches once as it crosses the threshold, without waiting for release. Its direction
// and physical distance do not depend on scrolling direction, pointer speed or screen scale.
void testWorkspaceSwipe() {
  for (bool natural : {false, true}) {
    for (int direction : {-1, 1}) {
      Run run({.scale = 2.0, .speed = 0.5, .tapToClick = false, .naturalScrolling = natural});
      run.feed(three());
      run.feed(three(direction * 4));
      assert(run.workspaces.empty());
      run.feed(three(direction * 9, 1));
      assert(run.workspaces == std::vector<int32_t>{-direction});
      run.feed(three(direction * 15));
      run.feed(three(-direction * 15));
      assert(run.workspaces.size() == 1);

      // The remaining fingers cannot scroll, coast or move the pointer as the others lift.
      run.feed({finger(1, 30, 20), finger(2, 45, 25)});
      run.feed({finger(1, 35, 25), finger(2, 50, 30)});
      run.feed({finger(1, 40, 30)});
      run.feed({finger(1, 45, 35)});
      run.feed({});
      assert(!run.total.dx && !run.total.dy);
      assert(!run.total.scrollVertical && !run.total.scrollHorizontal);
      assert(run.total.buttons.empty());
      assert(!run.gestures.coasting());

      // Lifting every finger allows a new swipe, including in the opposite direction.
      run.feed(three());
      run.feed(three(-direction * 9));
      run.feed({});
      assert((run.workspaces == std::vector<int32_t>{-direction, direction}));
    }
  }

  Run tapEnabled;
  tapEnabled.feed(three());
  tapEnabled.feed(three(-9));
  tapEnabled.feed({});
  assert(tapEnabled.workspaces == std::vector<int32_t>{1});
  assert(tapEnabled.total.buttons.empty());
}

void testSwipeRejections() {
  Run vertical;
  vertical.feed(three());
  vertical.feed(three(0, 10));
  vertical.feed({});
  assert(vertical.workspaces.empty() && vertical.total.empty());

  Run diagonal;
  diagonal.feed(three());
  diagonal.feed(three(10, 10));
  diagonal.feed({});
  assert(diagonal.workspaces.empty() && diagonal.total.empty());

  // One moving finger and fingers moving opposite ways are not a collective swipe.
  Run one;
  one.feed(three());
  one.feed({finger(1, 60, 20), finger(2, 45, 25), finger(3, 60, 30)});
  one.feed({});
  assert(one.workspaces.empty() && one.total.empty());

  Run opposed;
  opposed.feed(three());
  opposed.feed({finger(1, 40, 20), finger(2, 55, 25), finger(3, 50, 30)});
  opposed.feed({});
  assert(opposed.workspaces.empty() && opposed.total.empty());

  // A physical middle-button drag retains its pointer behavior.
  Run drag;
  drag.feed(three());
  drag.feed(three(), true);
  drag.feed(three(10), true);
  drag.feed(three(10), false);
  drag.feed({});
  assert(drag.workspaces.empty() && drag.total.dx > 0);
  assert(drag.total.buttons.size() == 2 && drag.total.buttons[0].first == 3);
}

// Contacts must travel together while the same three are down. Landing, replacement and
// interrupted three-finger contact reset the distance measurement.
void testSwipeContacts() {
  Run landing;
  landing.feed({finger(1, 20, 20), finger(2, 35, 25)});
  landing.feed(three());
  landing.feed(three(4));
  assert(landing.workspaces.empty());
  landing.feed(three(9));
  assert(landing.workspaces == std::vector<int32_t>{-1});

  Run replaced;
  replaced.feed(three());
  replaced.feed(three(4));
  replaced.feed({finger(1, 39, 20), finger(2, 54, 25), finger(4, 90, 30)});
  assert(replaced.workspaces.empty());
  replaced.feed({finger(1, 43, 20), finger(2, 58, 25), finger(4, 94, 30)});
  assert(replaced.workspaces.empty());
  replaced.feed({finger(1, 48, 20), finger(2, 63, 25), finger(4, 99, 30)});
  assert(replaced.workspaces == std::vector<int32_t>{-1});

  Run interrupted;
  interrupted.feed(three());
  interrupted.feed(three(4));
  interrupted.feed({finger(1, 34, 20), finger(2, 49, 25)});
  interrupted.feed(three(9));
  interrupted.feed(three(13));
  assert(interrupted.workspaces.empty());
  interrupted.feed(three(18));
  assert(interrupted.workspaces == std::vector<int32_t>{-1});

  // A thumb becoming a finger as another lifts is also a change in the active three contacts.
  Run promoted;
  auto contacts = three();
  contacts.push_back(finger(4, 60, 52));
  promoted.feed(contacts);
  contacts[0].x = unitsX(39);
  contacts[1].x = unitsX(54);
  contacts[2] = finger(4, 69, 52);
  contacts.pop_back();
  promoted.feed(contacts);
  assert(promoted.workspaces.empty());
  for (auto &contact : contacts) {
    contact.x += unitsX(9);
  }
  promoted.feed(contacts);
  assert(promoted.workspaces == std::vector<int32_t>{-1});

  // A palm or a resting thumb cannot supply the third finger needed for a swipe.
  for (bool palm : {false, true}) {
    Run ignored;
    auto contacts = three();
    contacts[2].finger = !palm;
    if (!palm) {
      contacts[2].y = unitsY(52);
    }
    ignored.feed(contacts);
    contacts[0].x += unitsX(10);
    contacts[1].x += unitsX(10);
    if (palm) {
      contacts[2].x += unitsX(10);
    }
    ignored.feed(contacts);
    assert(ignored.workspaces.empty());
  }
}

void testThreeFingerTap() {
  Run run;
  run.feed(three());
  run.feed(three(0.2));
  run.feed({finger(1, 30.2, 20), finger(2, 45.2, 25)});
  run.feed({finger(1, 30.2, 20)});
  run.feed({});
  assert(run.workspaces.empty());
  assert(!run.total.dx && !run.total.scrollVertical && !run.total.scrollHorizontal);
  assert(run.total.buttons.size() == 2 && run.total.buttons[0].first == 3);
}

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

// Real fingers resting for a two-finger tap wander by a fraction of a millimeter, landing and
// lifting a frame apart. That neither scrolls nor stops the tap.
void testUnsteadyTwoFingerTap() {
  Run run;
  run.feed({finger(1, 40, 30)});
  run.feed({finger(1, 40.1, 30), finger(2, 60, 30)});
  run.feed({finger(1, 40.2, 30.3), finger(2, 60.1, 30.4)});
  run.feed({finger(1, 40.1, 30.5), finger(2, 60.3, 30.2)});
  run.feed({finger(1, 40.1, 30.5, false), finger(2, 60.3, 30.2)});
  run.feed({finger(2, 60.3, 30.2, false)});

  assert(!run.total.scrollVertical && !run.total.scrollHorizontal);
  assert(run.total.buttons.size() == 2);
  assert((run.total.buttons[0] == std::make_pair<uint16_t, uint8_t>(2, 1)));
  assert((run.total.buttons[1] == std::make_pair<uint16_t, uint8_t>(2, 0)));
}

// Tap sensitivity scales how long a tap may last and how far it may move.
void testTapSensitivity() {
  auto tap = [](double sensitivity, int frames, double travel) {
    Run run({.tapSensitivity = sensitivity});
    run.feed({finger(1, 50, 30)});
    for (int i = 1; i < frames; ++i) {
      run.feed({finger(1, 50 + travel * i / (frames - 1), 30)});
    }
    run.feed({finger(1, 50 + travel, 30, false)});
    return run.total.buttons.size() == 2;
  };

  // 30 frames is 213 ms, longer than the 180 ms a tap lasts at 1.0.
  assert(tap(1.0, 3, 1.0));
  assert(!tap(1.0, 30, 0));
  assert(tap(1.5, 30, 0));
  assert(!tap(0.5, 20, 0));
  assert(!tap(1.0, 3, 2.0));
  assert(tap(2.0, 3, 2.0));
  assert(!tap(0.5, 3, 1.0));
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

// Scrolling waits until the fingers have moved farther than a tap may, then scrolls that distance
// at once.
void testScrollStart() {
  Run run;
  run.feed({finger(1, 40, 10), finger(2, 60, 10)});
  run.feed({finger(1, 40, 11.2), finger(2, 60, 11.2)});
  assert(!run.total.scrollVertical);
  run.feed({finger(1, 40, 12), finger(2, 60, 12)});
  assert(std::abs(run.total.scrollVertical - 80) <= 6);
}

// Once scrolling, it is reported every frame the fingers move, not held back until a whole detent:
// a movement of a fifth of a millimeter scrolls about eight 120ths.
void testSmoothScroll() {
  Run run;
  run.feed({finger(1, 40, 10), finger(2, 60, 10)});
  run.feed({finger(1, 40, 12), finger(2, 60, 12)});
  auto before = run.total.scrollVertical;
  run.feed({finger(1, 40, 12.2), finger(2, 60, 12.2)});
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

  auto coasted = run.coast();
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

// A touch scroll begins, changes and ends, and its gesture ends after its coasting, or at once when
// there is none: every scroll that begins comes to both ends exactly once.
void testScrollPhases() {
  using enum ScrollPhase;
  Run slow;
  for (int step = 0; step <= 20; ++step) {
    slow.feed({finger(1, 40, 10 + step * 0.15), finger(2, 60, 10 + step * 0.15)});
  }
  slow.feed({finger(1, 40, 13, false), finger(2, 60, 13, false)});
  assert(!slow.gestures.coasting());
  assert((slow.phases == std::vector{kBegan, kChanged, kEnded, kMomentumEnded}));

  Run flick;
  for (int step = 0; step <= 10; ++step) {
    flick.feed({finger(1, 40, 10 + step * 1.5), finger(2, 60, 10 + step * 1.5)});
  }
  flick.feed({});
  assert((flick.phases == std::vector{kBegan, kChanged, kEnded}));
  flick.coast();
  assert((flick.phases == std::vector{kBegan, kChanged, kEnded, kMomentum, kMomentumEnded}));

  // A finger landing while it coasts ends the gesture.
  Run stopped;
  for (int step = 0; step <= 10; ++step) {
    stopped.feed({finger(1, 40, 10 + step * 1.5), finger(2, 60, 10 + step * 1.5)});
  }
  stopped.feed({});
  stopped.feed({finger(3, 50, 30)});
  assert((stopped.phases == std::vector{kBegan, kChanged, kEnded, kMomentumEnded}));

  // A third finger landing stops the scroll as lifting one does, without coasting, and a second
  // scroll in the same touch begins again.
  Run third;
  for (int step = 0; step <= 10; ++step) {
    third.feed({finger(1, 40, 10 + step * 0.3), finger(2, 60, 10 + step * 0.3)});
  }
  third.feed({finger(1, 40, 13), finger(2, 60, 13), finger(3, 80, 20)});
  assert((third.phases == std::vector{kBegan, kChanged, kEnded, kMomentumEnded}));

  Run again;
  for (int step = 0; step <= 20; ++step) {
    again.feed({finger(1, 40, 10 + step * 0.15), finger(2, 60, 10 + step * 0.15)});
  }
  again.feed({finger(2, 60, 13)});
  for (int step = 0; step <= 20; ++step) {
    again.feed({finger(2, 60, 13 + step * 0.15), finger(4, 40, 13 + step * 0.15)});
  }
  again.feed({});
  assert(!again.gestures.coasting());
  assert((again.phases == std::vector{kBegan, kChanged, kEnded, kMomentumEnded, kBegan, kChanged,
                                      kEnded, kMomentumEnded}));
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

// With the button held by one contact, two fingers moving together scroll without moving the
// pointer, wherever the holding one is and whatever the device takes it for. Lifting one goes back
// to dragging with the other.
void testHeldScroll() {
  using enum ScrollPhase;
  TouchContact palm = finger(1, 20, 30);
  palm.finger = false;
  for (const auto &holder : {finger(1, 50, 52), finger(1, 20, 30), palm}) {
    Run run;
    run.feed({holder});
    run.feed({holder}, true);
    run.feed({holder, finger(2, 50, 10)}, true);
    for (int step = 1; step <= 20; ++step) {
      run.feed({holder, finger(2, 50 + step * 0.1, 10)}, true);
    }
    assert(run.total.dx > 0 && run.phases.empty());

    auto dragged = run.total.dx;
    run.feed({holder, finger(2, 52, 10), finger(3, 70, 10)}, true);
    for (int step = 1; step <= 60; ++step) {
      run.feed({holder, finger(2, 52, 10 + step * 0.15), finger(3, 70, 10 + step * 0.15)}, true);
    }
    assert(std::abs(run.total.scrollVertical - 360) <= 6);
    assert(run.total.dx == dragged && !run.total.dy);
    assert((run.phases == std::vector{kBegan, kChanged}));

    // The finger left as the other lifts drags again once it has moved far enough to mean it.
    run.feed({holder, finger(2, 52, 19)}, true);
    run.feed({holder, finger(2, 52, 19.7)}, true);
    assert((run.phases == std::vector{kBegan, kChanged, kEnded, kMomentumEnded}));
    assert(run.total.dx == dragged && !run.total.dy);
    for (int step = 1; step <= 20; ++step) {
      run.feed({holder, finger(2, 52, 19.7 + step * 0.15)}, true);
    }
    assert(run.total.dy > 0);

    run.feed({holder, finger(2, 52, 22.7)}, false);
    assert(run.total.buttons.size() == 2 && run.total.buttons[1].second == 0);
    assert(!run.gestures.coasting());
  }
}

// Letting go of the button ends the scroll before the release, and leaves nothing coasting.
void testHeldScrollRelease() {
  using enum ScrollPhase;
  Run run;
  auto thumb = finger(1, 50, 52);
  run.feed({thumb});
  run.feed({thumb}, true);
  run.feed({thumb, finger(2, 40, 10), finger(3, 60, 10)}, true);
  for (int step = 1; step <= 10; ++step) {
    run.feed({thumb, finger(2, 40, 10 + step * 1.5), finger(3, 60, 10 + step * 1.5)}, true);
  }
  run.feed({finger(2, 40, 25), finger(3, 60, 25)}, false);
  assert((run.phases == std::vector{kBegan, kChanged, kEnded, kMomentumEnded}));
  run.feed({});
  assert(!run.gestures.coasting());
  assert(run.phases.size() == 4 && run.total.buttons.size() == 2);
}

// With the button held and two other fingers down, one of them moving alone still drags.
void testHeldDragBesideRestingFinger() {
  Run run;
  auto thumb = finger(1, 50, 52);
  run.feed({thumb});
  run.feed({thumb}, true);
  run.feed({thumb, finger(2, 30, 20), finger(3, 60, 20)}, true);
  for (int step = 1; step <= 50; ++step) {
    run.feed({thumb, finger(2, 30 + step * 0.1, 20), finger(3, 60, 20)}, true);
  }
  assert(std::abs(run.total.dx - 20) <= 1);
  assert(run.phases.empty());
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
  testWorkspaceSwipe();
  testSwipeRejections();
  testSwipeContacts();
  testThreeFingerTap();
  testSlowMotion();
  testAcceleration();
  testTap();
  testTwoFingerTap();
  testUnsteadyTwoFingerTap();
  testTapSensitivity();
  testNotTaps();
  testScroll();
  testScrollStart();
  testSmoothScroll();
  testScrollLiftsOneByOne();
  testCoasting();
  testScrollPhases();
  testClicks();
  testClickDrag();
  testHeldScroll();
  testHeldScrollRelease();
  testHeldDragBesideRestingFinger();
  testRestingThumb();
  testPalm();
  testScale();
  testSpeed();
  return 0;
}

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Touchscreen gesture tests
 **********************************************************/
#include "touchscreen.h"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <vector>

using namespace desktop::compositor;

namespace {
// The Dell XPS 13's touchscreen: 32768 x 32768 units over 288 x 180 mm, covering a panel shown at
// 1920 x 1200 logical units.
const TouchscreenSurface kSurface = {
    .width = 32768, .height = 32768, .widthMicrometers = 288000, .heightMicrometers = 180000};
const TouchscreenScale kScale = {.logicalPerUnitX = 1920.0 / 32768,
                                 .logicalPerUnitY = 1200.0 / 32768};

constexpr uint64_t kInterval = 8000; // between frames, in microseconds

constexpr uint16_t kLeft = 1;
constexpr uint16_t kRight = 2;
constexpr uint8_t kRelease = 0;
constexpr uint8_t kPress = 1;

int32_t unitsX(double millimeters) {
  return static_cast<int32_t>(std::lround(millimeters * 32768 / 288));
}
int32_t unitsY(double millimeters) {
  return static_cast<int32_t>(std::lround(millimeters * 32768 / 180));
}

TouchContact finger(uint32_t identifier, double x, double y, bool isFinger = true) {
  return {.identifier = identifier,
          .x = unitsX(x),
          .y = unitsY(y),
          .touching = true,
          .finger = isFinger};
}

// Feeds frames, both clocks advancing together, and keeps what they report.
struct Run {
  TouchscreenGestures gestures{kSurface};
  uint64_t time = 1000000;
  std::vector<TouchPointer> reports;

  Run() { gestures.configure(kScale); }

  std::vector<TouchPointer> feed(std::vector<TouchContact> contacts) {
    time += kInterval;
    auto output = gestures.frame({.time = time, .arrived = time, .contacts = std::move(contacts)});
    reports.insert(reports.end(), output.begin(), output.end());
    return output;
  }

  // Waits `microseconds` with the contacts still, reporting each frame.
  void hold(std::vector<TouchContact> contacts, uint64_t microseconds) {
    for (uint64_t waited = 0; waited < microseconds; waited += kInterval) {
      feed(contacts);
    }
  }

  std::vector<TouchPointer> lift() { return feed({}); }

  std::vector<std::pair<uint16_t, uint8_t>> buttons() const {
    std::vector<std::pair<uint16_t, uint8_t>> pressed;
    for (const auto &report : reports) {
      if (report.button) {
        pressed.emplace_back(report.button, report.action);
      }
    }
    return pressed;
  }

  int32_t scrolledVertically() const {
    int32_t total = 0;
    for (const auto &report : reports) {
      total += report.scrollVertical;
    }
    return total;
  }

  int32_t scrolledHorizontally() const {
    int32_t total = 0;
    for (const auto &report : reports) {
      total += report.scrollHorizontal;
    }
    return total;
  }

  // The scroll phases reported, a run of changes or of momentum as one.
  std::vector<ScrollPhase> phases() const {
    std::vector<ScrollPhase> seen;
    for (const auto &report : reports) {
      auto distance = report.scrollVertical || report.scrollHorizontal;
      auto ends = report.scrollPhase == ScrollPhase::kEnded ||
                  report.scrollPhase == ScrollPhase::kMomentumEnded;
      if (!distance && !ends) {
        continue;
      }
      assert(report.scrollPhase != ScrollPhase::kWheel);
      if (seen.empty() || seen.back() != report.scrollPhase ||
          report.scrollPhase == ScrollPhase::kBegan) {
        seen.push_back(report.scrollPhase);
      }
    }
    return seen;
  }

  // Coasts until it stops.
  void coast() {
    uint64_t now = 50000000;
    for (int step = 0; step < 1000 && gestures.coasting(); ++step) {
      now += 16000;
      auto output = gestures.coast(now);
      reports.insert(reports.end(), output.begin(), output.end());
    }
    assert(!gestures.coasting());
  }
};

void testTap() {
  Run run;
  auto landed = run.feed({finger(1, 100, 50)});
  // The pointer goes where the finger landed at once, with nothing pressed.
  assert(landed.size() == 1);
  assert(landed[0].moves && landed[0].x == unitsX(100) && landed[0].y == unitsY(50));
  assert(!landed[0].button);

  run.feed({finger(1, 100.5, 50.5)});
  auto lifted = run.lift();
  assert(lifted.size() == 2);
  assert(lifted[0].moves && lifted[0].x == unitsX(100) && lifted[0].y == unitsY(50));
  assert(lifted[0].button == kLeft && lifted[0].action == kPress);
  assert(lifted[1].button == kLeft && lifted[1].action == kRelease);
  assert(!run.gestures.deadline());
}

void testDoubleTap() {
  Run run;
  run.feed({finger(1, 100, 50)});
  run.lift();
  run.hold({}, 100000);

  // A second tap soon after and near enough clicks where the first did.
  auto landed = run.feed({finger(2, 103, 51)});
  assert(landed[0].x == unitsX(100) && landed[0].y == unitsY(50));
  auto lifted = run.lift();
  assert(lifted[0].x == unitsX(100) && lifted[0].y == unitsY(50));

  // A scroll between them ends the pair.
  run.feed({finger(5, 100, 50)});
  run.feed({finger(5, 110, 50)});
  run.lift();
  landed = run.feed({finger(6, 101, 50)});
  assert(landed[0].x == unitsX(101));
  run.lift();

  // Later, or farther, it clicks where it lands.
  run.hold({}, 600000);
  landed = run.feed({finger(3, 103, 51)});
  assert(landed[0].x == unitsX(103) && landed[0].y == unitsY(51));
  run.lift();
  landed = run.feed({finger(4, 120, 51)});
  assert(landed[0].x == unitsX(120));
  run.lift();
}

void testDrag() {
  Run run;
  run.feed({finger(1, 100, 50)});
  run.feed({finger(1, 101, 50)});
  assert(run.buttons().empty());

  // Held until it presses, then moving farther than a tap may, it follows the finger.
  auto pressed = run.gestures.wait(run.gestures.deadline());
  assert(pressed.size() == 1 && pressed[0].button == kLeft && pressed[0].action == kPress);
  assert(pressed[0].x == unitsX(100));
  run.reports.insert(run.reports.end(), pressed.begin(), pressed.end());
  auto moved = run.feed({finger(1, 104, 50)});
  assert(moved.size() == 1 && moved[0].moves && !moved[0].button && moved[0].x == unitsX(104));

  moved = run.feed({finger(1, 110, 60)});
  assert(moved.size() == 1 && moved[0].moves && moved[0].x == unitsX(110));
  assert(moved[0].y == unitsY(60));

  // Other fingers landing while it holds the button change nothing.
  assert(run.feed({finger(1, 110, 60), finger(2, 150, 60)}).empty());
  moved = run.feed({finger(1, 112, 60), finger(2, 150, 70)});
  assert(moved.size() == 1 && moved[0].x == unitsX(112));

  auto lifted = run.feed({finger(2, 150, 70)});
  assert(lifted.size() == 1 && lifted[0].button == kLeft && lifted[0].action == kRelease);
  assert(run.feed({finger(2, 160, 80)}).empty());
  assert(run.lift().empty());
  assert((run.buttons() ==
          std::vector<std::pair<uint16_t, uint8_t>>{{kLeft, kPress}, {kLeft, kRelease}}));
}

void testHold() {
  Run run;
  run.feed({finger(1, 100, 50)});
  auto deadline = run.gestures.deadline();
  assert(deadline == run.time + 300000);
  assert(run.gestures.wait(deadline - 1).empty());

  auto pressed = run.gestures.wait(deadline);
  assert(pressed.size() == 1 && pressed[0].button == kLeft && pressed[0].action == kPress);
  assert(pressed[0].x == unitsX(100));
  assert(!run.gestures.deadline());

  // Held, it stays where it pressed through a finger's unsteadiness.
  assert(run.feed({finger(1, 101, 50.5)}).empty());
  auto moved = run.feed({finger(1, 105, 50)});
  assert(moved.size() == 1 && moved[0].moves && moved[0].x == unitsX(105));

  auto lifted = run.lift();
  assert(lifted.size() == 1 && lifted[0].button == kLeft && lifted[0].action == kRelease);

  // Frames past the time press as well, without waiting.
  Run framed;
  framed.feed({finger(1, 100, 50)});
  framed.hold({finger(1, 100, 50)}, 310000);
  assert((framed.buttons() == std::vector<std::pair<uint16_t, uint8_t>>{{kLeft, kPress}}));
}

void testTwoFingerTap() {
  Run run;
  run.feed({finger(1, 100, 50)});
  run.feed({finger(1, 100, 50), finger(2, 120, 50)});
  assert(!run.gestures.deadline());
  run.hold({finger(1, 100.5, 50), finger(2, 120, 50.5)}, 80000);
  run.lift();
  assert((run.buttons() ==
          std::vector<std::pair<uint16_t, uint8_t>>{{kRight, kPress}, {kRight, kRelease}}));
  // Where the first finger landed.
  for (const auto &report : run.reports) {
    if (report.button == kRight && report.action == kPress) {
      assert(report.moves && report.x == unitsX(100) && report.y == unitsY(50));
    }
  }

  // The fingers lifting one at a time are still a tap.
  Run apart;
  apart.feed({finger(1, 100, 50), finger(2, 120, 50)});
  apart.hold({finger(1, 100, 50), finger(2, 120, 50)}, 60000);
  apart.feed({finger(2, 120, 50)});
  apart.feed({finger(2, 120, 50)});
  assert(apart.buttons().empty());
  apart.lift();
  assert((apart.buttons() ==
          std::vector<std::pair<uint16_t, uint8_t>>{{kRight, kPress}, {kRight, kRelease}}));

  // A finger landing after the first lifts makes it something else.
  Run replaced;
  replaced.feed({finger(1, 100, 50), finger(2, 120, 50)});
  replaced.feed({finger(2, 120, 50)});
  replaced.feed({finger(2, 120, 50), finger(3, 140, 50)});
  replaced.lift();
  assert(replaced.buttons().empty());

  // Held too long, it does nothing.
  Run slow;
  slow.feed({finger(1, 100, 50), finger(2, 120, 50)});
  slow.hold({finger(1, 100, 50), finger(2, 120, 50)}, 400000);
  slow.lift();
  assert(slow.buttons().empty());
}

void testOneFingerScroll() {
  Run run;
  run.feed({finger(1, 100, 50)});
  // Moving slowly down 30 mm brings what is above into view: 200 logical units, 600 120ths of a
  // detent, away from the user.
  for (int step = 1; step <= 60; ++step) {
    run.feed({finger(1, 100, 50 + step * 0.5)});
    run.hold({finger(1, 100, 50 + step * 0.5)}, 16000);
  }
  assert(!run.gestures.deadline());
  run.hold({finger(1, 100, 80)}, 100000);
  run.lift();
  assert(std::abs(run.scrolledVertically() - 600) <= 3);
  assert(run.scrolledHorizontally() == 0);
  // It begins where the finger landed, and never moves the pointer with the finger.
  for (const auto &report : run.reports) {
    if (report.scrollPhase == ScrollPhase::kBegan) {
      assert(report.moves && report.x == unitsX(100) && report.y == unitsY(50));
    } else {
      assert(!report.moves || report.y == unitsY(50));
    }
  }
  assert(run.buttons().empty());
  assert(!run.gestures.coasting());
  assert(
      (run.phases() == std::vector<ScrollPhase>{ScrollPhase::kBegan, ScrollPhase::kChanged,
                                                ScrollPhase::kEnded, ScrollPhase::kMomentumEnded}));

  // Another finger landing while one scrolls changes nothing.
  Run joined;
  joined.feed({finger(1, 100, 50)});
  for (int step = 1; step <= 10; ++step) {
    joined.feed({finger(1, 100, 50 + step)});
    joined.hold({finger(1, 100, 50 + step)}, 16000);
  }
  auto scrolled = joined.scrolledVertically();
  joined.feed({finger(1, 100, 60), finger(2, 140, 60)});
  joined.feed({finger(1, 100, 70), finger(2, 140, 60)});
  joined.hold({finger(1, 100, 70), finger(2, 140, 60)}, 100000);
  assert(joined.scrolledVertically() > scrolled);
  joined.lift();
  assert(joined.buttons().empty());

  // A flick coasts.
  Run flicked;
  flicked.feed({finger(1, 100, 50)});
  for (int step = 1; step <= 10; ++step) {
    flicked.feed({finger(1, 100, 50 + step * 3)});
  }
  flicked.lift();
  assert(flicked.gestures.coasting());
}

void testScroll() {
  Run run;
  run.feed({finger(1, 100, 50), finger(2, 120, 50)});
  // Moving slowly down 30 mm brings what is above into view: 200 logical units, 600 120ths of a
  // detent, away from the user.
  for (int step = 1; step <= 60; ++step) {
    run.feed({finger(1, 100, 50 + step * 0.5), finger(2, 120, 50 + step * 0.5)});
    run.hold({finger(1, 100, 50 + step * 0.5), finger(2, 120, 50 + step * 0.5)}, 16000);
  }
  run.hold({finger(1, 100, 80), finger(2, 120, 80)}, 100000);
  run.lift();
  assert(std::abs(run.scrolledVertically() - 600) <= 3);
  assert(run.scrolledHorizontally() == 0);
  // It begins where the first finger landed, in case a mouse has taken the pointer since.
  for (const auto &report : run.reports) {
    if (report.scrollPhase == ScrollPhase::kBegan) {
      assert(report.moves && report.x == unitsX(100) && report.y == unitsY(50));
    }
  }
  assert(run.buttons().empty());
  assert(!run.gestures.coasting());
  assert(
      (run.phases() == std::vector<ScrollPhase>{ScrollPhase::kBegan, ScrollPhase::kChanged,
                                                ScrollPhase::kEnded, ScrollPhase::kMomentumEnded}));

  // Moving right shows what is to the left.
  Run sideways;
  sideways.feed({finger(1, 100, 50), finger(2, 120, 50)});
  for (int step = 1; step <= 20; ++step) {
    sideways.feed({finger(1, 100 + step, 50), finger(2, 120 + step, 50)});
    sideways.hold({finger(1, 100 + step, 50), finger(2, 120 + step, 50)}, 16000);
  }
  sideways.hold({finger(1, 120, 50), finger(2, 140, 50)}, 100000);
  sideways.lift();
  assert(sideways.scrolledHorizontally() < -300);
  assert(sideways.scrolledVertically() == 0);
}

void testFlick() {
  Run run;
  run.feed({finger(1, 100, 50), finger(2, 120, 50)});
  for (int step = 1; step <= 10; ++step) {
    run.feed({finger(1, 100, 50 + step * 3), finger(2, 120, 50 + step * 3)});
  }
  auto flicked = run.scrolledVertically();
  run.lift();
  assert(run.gestures.coasting());
  run.coast();
  assert(run.scrolledVertically() > flicked);
  assert((run.phases() == std::vector<ScrollPhase>{ScrollPhase::kBegan, ScrollPhase::kChanged,
                                                   ScrollPhase::kEnded, ScrollPhase::kMomentum,
                                                   ScrollPhase::kMomentumEnded}));

  // A finger landing while it coasts stops it, and neither clicks nor presses.
  Run stopped;
  stopped.feed({finger(1, 100, 50), finger(2, 120, 50)});
  for (int step = 1; step <= 10; ++step) {
    stopped.feed({finger(1, 100, 50 + step * 3), finger(2, 120, 50 + step * 3)});
  }
  stopped.lift();
  assert(stopped.gestures.coasting());
  auto landed = stopped.feed({finger(3, 100, 50)});
  assert(!stopped.gestures.coasting());
  assert(!landed.empty() && landed[0].scrollPhase == ScrollPhase::kMomentumEnded);
  assert(!stopped.gestures.deadline());
  stopped.hold({finger(3, 100, 50)}, 400000);
  assert(stopped.lift().empty());
  assert(stopped.buttons().empty());

  // Moving on, it scrolls.
  Run caught;
  caught.feed({finger(1, 100, 50)});
  for (int step = 1; step <= 10; ++step) {
    caught.feed({finger(1, 100, 50 + step * 3)});
  }
  caught.lift();
  assert(caught.gestures.coasting());
  caught.feed({finger(2, 100, 50)});
  auto coasted = caught.scrolledVertically();
  for (int step = 1; step <= 10; ++step) {
    caught.feed({finger(2, 100, 50 + step)});
    caught.hold({finger(2, 100, 50 + step)}, 16000);
  }
  assert(caught.scrolledVertically() > coasted);
  caught.lift();
  assert(caught.buttons().empty());
}

void testThreeFingers() {
  Run run;
  run.feed({finger(1, 100, 50), finger(2, 120, 50), finger(3, 140, 50)});
  for (int step = 1; step <= 10; ++step) {
    run.feed({finger(1, 100, 50 + step * 2), finger(2, 120, 50 + step * 2),
              finger(3, 140, 50 + step * 2)});
  }
  run.lift();
  assert(run.buttons().empty());
  assert(run.scrolledVertically() == 0);

  // A third finger joining two ends their scroll.
  Run joined;
  joined.feed({finger(1, 100, 50), finger(2, 120, 50)});
  for (int step = 1; step <= 10; ++step) {
    joined.feed({finger(1, 100, 50 + step), finger(2, 120, 50 + step)});
    joined.hold({finger(1, 100, 50 + step), finger(2, 120, 50 + step)}, 16000);
  }
  auto scrolled = joined.scrolledVertically();
  assert(scrolled > 0);
  joined.feed({finger(1, 100, 60), finger(2, 120, 60), finger(3, 140, 60)});
  joined.feed({finger(1, 100, 70), finger(2, 120, 70), finger(3, 140, 70)});
  joined.lift();
  assert(joined.scrolledVertically() == scrolled);
  assert(joined.phases().back() == ScrollPhase::kMomentumEnded);
  assert(!joined.gestures.coasting());
  assert(joined.buttons().empty());
}

void testPalm() {
  Run run;
  // A palm alone does nothing.
  assert(run.feed({finger(1, 50, 150, false)}).empty());
  assert(run.feed({finger(1, 60, 150, false)}).empty());

  // A finger beside it taps.
  run.feed({finger(1, 60, 150, false), finger(2, 100, 50)});
  run.feed({finger(1, 60, 150, false)});
  assert((run.buttons() ==
          std::vector<std::pair<uint16_t, uint8_t>>{{kLeft, kPress}, {kLeft, kRelease}}));

  // A contact judged a palm stays one until it lifts.
  run.reports.clear();
  run.feed({finger(1, 60, 150)});
  run.feed({finger(1, 70, 150)});
  run.lift();
  assert(run.reports.empty());

  // A pointing finger judged a palm ends its touch without a click.
  run.feed({finger(3, 100, 50)});
  run.feed({finger(3, 100, 50, false)});
  run.lift();
  assert(run.buttons().empty());
}

void testCancel() {
  Run run;
  run.feed({finger(1, 100, 50)});
  run.hold({finger(1, 100, 50)}, 310000);
  run.feed({finger(1, 110, 50)});
  auto canceled = run.gestures.cancel();
  assert(canceled.size() == 1 && canceled[0].button == kLeft && canceled[0].action == kRelease);
  run.reports.insert(run.reports.end(), canceled.begin(), canceled.end());
  assert(run.feed({finger(1, 120, 50)}).empty());
  assert(run.lift().empty());

  // Afterward, touches work again.
  run.feed({finger(2, 100, 50)});
  run.lift();
  assert(run.buttons().size() == 4);

  // Canceling a scroll ends it, with one finger or two.
  for (auto two : {false, true}) {
    Run scrolling;
    for (int step = 0; step <= 10; ++step) {
      std::vector<TouchContact> contacts = {finger(1, 100, 50 + step)};
      if (two) {
        contacts.push_back(finger(2, 120, 50 + step));
      }
      scrolling.feed(contacts);
    }
    auto ended = scrolling.gestures.cancel();
    assert(ended.size() == 2 && ended[0].scrollPhase == ScrollPhase::kEnded &&
           ended[1].scrollPhase == ScrollPhase::kMomentumEnded);
  }
}

void testNoSize() {
  // A surface without a physical size is measured by the area it covers.
  TouchscreenGestures gestures({.width = 4096, .height = 4096});
  gestures.configure({.logicalPerUnitX = 1920.0 / 4096, .logicalPerUnitY = 1200.0 / 4096});
  uint64_t time = 1000000;
  gestures.frame({.time = time,
                  .arrived = time,
                  .contacts = {{.identifier = 1, .x = 100, .y = 100, .touching = true}}});
  // 20 units is 9.4 logical units, about 2.5 mm: farther than a tap may move.
  time += kInterval;
  auto moved =
      gestures.frame({.time = time,
                      .arrived = time,
                      .contacts = {{.identifier = 1, .x = 120, .y = 100, .touching = true}}});
  assert(moved.size() == 1 && moved[0].scrollPhase == ScrollPhase::kBegan);
  assert(moved[0].scrollHorizontal < 0);
}
} // namespace

int main() {
  testTap();
  testDoubleTap();
  testDrag();
  testHold();
  testTwoFingerTap();
  testOneFingerScroll();
  testScroll();
  testFlick();
  testThreeFingers();
  testPalm();
  testCancel();
  testNoSize();
  return 0;
}

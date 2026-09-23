/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Window placement tests
 *   Desktop Core Program
 **********************************************************/
#include "layout.h"

#include <stdio.h>
#include <vector>

// Where a window goes is policy, and policy is testable on the build machine without booting
// anything. Exactly the arrangement services/vfs/naming_test.cpp uses.
namespace {

int failures = 0;

void check(const char *what, const desktop::compositor::Rectangle &got,
           const desktop::compositor::Rectangle &wanted) {
  if (got != wanted) {
    printf("%s: expected %ux%u at %u,%u, got %ux%u at %u,%u\n", what, wanted.width, wanted.height,
           wanted.x, wanted.y, got.width, got.height, got.x, got.y);
    ++failures;
  }
}

void check(const char *what, const std::vector<uint32_t> &got,
           const std::vector<uint32_t> &wanted) {
  if (got != wanted) {
    printf("%s: %zu window(s) where %zu were expected\n", what, got.size(), wanted.size());
    ++failures;
  }
}

void check(const char *what, bool got, bool wanted) {
  if (got != wanted) {
    printf("%s: expected %s\n", what, wanted ? "true" : "false");
    ++failures;
  }
}

// Every window together covers the screen exactly and no two of them overlap, which is the whole
// claim tiling makes. Checked by area rather than by naming the rectangles, so that it holds for
// arrangements this file does not spell out.
void covers(const char *what, const desktop::compositor::Layout &layout, uint32_t width,
            uint32_t height) {
  auto order = layout.order();
  uint64_t total = 0;

  for (size_t index = 0; index < order.size(); ++index) {
    auto area = layout.areaOf(order[index]);
    total += static_cast<uint64_t>(area.width) * area.height;

    if (!desktop::compositor::Rectangle{0, 0, width, height}.holds(area)) {
      printf("%s: window %u is not inside the screen\n", what, order[index]);
      ++failures;
    }

    for (size_t other = 0; other < index; ++other) {
      if (!layout.areaOf(order[other]).meet(area).empty()) {
        printf("%s: windows %u and %u overlap\n", what, order[other], order[index]);
        ++failures;
      }
    }
  }

  if (total != static_cast<uint64_t>(width) * height) {
    printf("%s: %llu square units of a %ux%u screen are covered\n", what,
           static_cast<unsigned long long>(total), width, height);
    ++failures;
  }
}
} // namespace

int main() {
  using desktop::compositor::Frame;
  using desktop::compositor::Layout;
  using desktop::compositor::Part;
  using desktop::compositor::Rectangle;

  // One window, then two, then a window to each quadrant. The direction alternates, and a tie
  // between two windows of the same size goes to the newer -- which is what makes the third window
  // halve the second rather than the first.
  {
    Layout layout;
    layout.resize(1280, 960);

    check("a window nothing placed", layout.areaOf(1), Rectangle{});
    check("and it is not held", layout.holds(1), false);

    layout.add(1);
    check("one window fills the screen", layout.areaOf(1), Rectangle{0, 0, 1280, 960});
    check("and it is held", layout.holds(1), true);
    covers("one window", layout, 1280, 960);

    layout.add(2);
    check("the first window takes the left", layout.areaOf(1), Rectangle{0, 0, 640, 960});
    check("and the second the right", layout.areaOf(2), Rectangle{640, 0, 640, 960});
    covers("two windows", layout, 1280, 960);

    layout.add(3);
    check("the first window keeps the left", layout.areaOf(1), Rectangle{0, 0, 640, 960});
    check("the second takes the top right", layout.areaOf(2), Rectangle{640, 0, 640, 480});
    check("and the third the bottom right", layout.areaOf(3), Rectangle{640, 480, 640, 480});
    covers("three windows", layout, 1280, 960);

    layout.add(4);
    check("the first window takes the top left", layout.areaOf(1), Rectangle{0, 0, 640, 480});
    check("the fourth the bottom left", layout.areaOf(4), Rectangle{0, 480, 640, 480});
    check("the second is still the top right", layout.areaOf(2), Rectangle{640, 0, 640, 480});
    check("and the third the bottom right", layout.areaOf(3), Rectangle{640, 480, 640, 480});
    covers("four windows", layout, 1280, 960);

    check("oldest to newest", layout.order(), std::vector<uint32_t>{1, 2, 3, 4});

    // Adding one that is here does nothing. Nothing is split, so nothing moves.
    layout.add(1);
    check("adding a window twice", layout.order(), std::vector<uint32_t>{1, 2, 3, 4});
    check("and it stays where it was", layout.areaOf(1), Rectangle{0, 0, 640, 480});
  }

  // Closing windows undoes exactly what opening them did: a window's area goes back to what it was
  // split from, and the rest of the screen does not move.
  {
    Layout layout;
    layout.resize(1280, 960);
    layout.add(1);
    layout.add(2);
    layout.add(3);
    layout.add(4);

    layout.remove(4);
    check("the first window has the left again", layout.areaOf(1), Rectangle{0, 0, 640, 960});
    check("and the right is untouched", layout.areaOf(2), Rectangle{640, 0, 640, 480});
    covers("after the fourth closed", layout, 1280, 960);

    layout.remove(3);
    check("the second window has the right again", layout.areaOf(2), Rectangle{640, 0, 640, 960});
    check("and the first still has the left", layout.areaOf(1), Rectangle{0, 0, 640, 960});
    covers("after the third closed", layout, 1280, 960);

    layout.remove(2);
    check("the last window fills the screen", layout.areaOf(1), Rectangle{0, 0, 1280, 960});
    covers("after the second closed", layout, 1280, 960);

    layout.remove(1);
    check("and an empty screen holds nothing", layout.order(), std::vector<uint32_t>{});
    check("a removed window is placed nowhere", layout.areaOf(1), Rectangle{});
    layout.remove(1);
    check("removing one twice", layout.order(), std::vector<uint32_t>{});
  }

  // A window closing from the middle gives its area to its own half rather than to the whole
  // screen: what it was split from is what gets it back.
  {
    Layout layout;
    layout.resize(1280, 960);
    layout.add(1);
    layout.add(2);
    layout.add(3);
    layout.add(4);

    layout.remove(2);
    check("the third window takes the whole right", layout.areaOf(3), Rectangle{640, 0, 640, 960});
    check("and the left is still two windows", layout.areaOf(1), Rectangle{0, 0, 640, 480});
    check("both of them", layout.areaOf(4), Rectangle{0, 480, 640, 480});
    covers("after one of four closed", layout, 1280, 960);
  }

  {
    Layout layout;
    layout.add(1);
    layout.add(2);

    // A screen of no size places nothing. The compositor asks before the display has answered, and
    // a window told it was zero by zero is better than one told a rectangle nobody has.
    check("a screen with no size", layout.areaOf(1), Rectangle{});
    check("but the windows are held", layout.holds(2), true);

    layout.resize(800, 600);
    check("and once it has one", layout.areaOf(1), Rectangle{0, 0, 400, 600});

    layout.resize(1920, 1080);
    check("a screen that changed size", layout.areaOf(1), Rectangle{0, 0, 960, 1080});
    check("and the window beside it", layout.areaOf(2), Rectangle{960, 0, 960, 1080});
    covers("a screen that changed size", layout, 1920, 1080);
  }

  // An odd screen is divided exactly rather than evenly: what one side rounds away, the other one
  // gets, so there is no column of the screen belonging to neither.
  {
    Layout layout;
    layout.resize(1281, 961);
    layout.add(1);
    layout.add(2);
    layout.add(3);
    check("an odd screen divides exactly", layout.areaOf(1), Rectangle{0, 0, 640, 961});
    check("with the remainder on the other side", layout.areaOf(2), Rectangle{640, 0, 641, 480});
    check("in both directions", layout.areaOf(3), Rectangle{640, 480, 641, 481});
    covers("an odd screen", layout, 1281, 961);
  }

  // A divider is what a person can move. Dragging an edge that is one changes how two windows share
  // what they have; dragging one that is the screen's own changes nothing.
  {
    Layout layout;
    layout.resize(1280, 960);
    layout.add(1);
    layout.add(2);

    layout.divide(1, Part::kRight, 800, 0);
    check("a divider dragged right", layout.areaOf(1), Rectangle{0, 0, 800, 960});
    check("gives the other window the rest", layout.areaOf(2), Rectangle{800, 0, 480, 960});
    covers("after a divider moved", layout, 1280, 960);

    // The same divider from the other side, which is the second window's left edge.
    layout.divide(2, Part::kLeft, 300, 0);
    check("and from the other side", layout.areaOf(1), Rectangle{0, 0, 300, 960});
    check("the window on the right grows", layout.areaOf(2), Rectangle{300, 0, 980, 960});

    // The screen's own edges are nobody's divider.
    layout.divide(1, Part::kLeft, 200, 0);
    check("dragging the screen's left edge", layout.areaOf(1), Rectangle{0, 0, 300, 960});
    layout.divide(1, Part::kTop, 0, 200);
    check("or its top", layout.areaOf(1), Rectangle{0, 0, 300, 960});
    layout.divide(2, Part::kRight, 900, 0);
    check("or its right", layout.areaOf(2), Rectangle{300, 0, 980, 960});

    // Neither side may be squeezed past what a frame needs.
    layout.divide(1, Part::kRight, 10, 0);
    check("a divider pushed past the minimum", layout.areaOf(1),
          Rectangle{0, 0, Frame::kMinimumWidth, 960});
    layout.divide(1, Part::kRight, 5000, 0);
    check("and past it the other way", layout.areaOf(1),
          Rectangle{0, 0, 1280 - Frame::kMinimumWidth, 960});

    layout.divide(3, Part::kRight, 500, 0);
    check("dragging a window nothing holds", layout.areaOf(1),
          Rectangle{0, 0, 1280 - Frame::kMinimumWidth, 960});
  }

  // A corner moves one divider of each direction, and a window has at most one of each.
  {
    Layout layout;
    layout.resize(1280, 960);
    layout.add(1);
    layout.add(2);
    layout.add(3);
    layout.add(4);

    // The second window's bottom left corner: the divider down the middle and the one across the
    // right half.
    layout.divide(2, Part::kBottomLeft, 500, 300);
    check("a corner moves the divider beside it", layout.areaOf(2), Rectangle{500, 0, 780, 300});
    check("and the one under it", layout.areaOf(3), Rectangle{500, 300, 780, 660});
    check("the windows on the left follow", layout.areaOf(1), Rectangle{0, 0, 500, 480});
    check("both of them", layout.areaOf(4), Rectangle{0, 480, 500, 480});
    covers("after a corner moved", layout, 1280, 960);
  }

  // A divider somebody moved is kept as a share of the screen rather than as a place on it, so a
  // screen that changed size keeps the arrangement instead of the pixels.
  {
    Layout layout;
    layout.resize(1000, 800);
    layout.add(1);
    layout.add(2);

    layout.divide(1, Part::kRight, 700, 0);
    layout.resize(2000, 800);
    check("a divider follows the screen", layout.areaOf(1), Rectangle{0, 0, 1400, 800});
    covers("a screen that grew", layout, 2000, 800);

    // Until the screen is too small for where it was put, and then it stops as far over as the
    // window on the other side of it allows.
    layout.resize(2 * Frame::kMinimumWidth + 40, 800);
    check("a screen that shrank holds it", layout.areaOf(2),
          Rectangle{Frame::kMinimumWidth + 40, 0, Frame::kMinimumWidth, 800});
    covers("a screen that shrank", layout, 2 * Frame::kMinimumWidth + 40, 800);

    // And a screen too small for both keeps them on it rather than off it.
    layout.resize(100, 60);
    covers("a screen too small for either", layout, 100, 60);
  }

  // What a drag on an edge would move, which is what decides whether it shows a resize cursor. An
  // edge of the screen moves nothing; a corner with one divider moves that one.
  {
    Layout layout;
    layout.resize(1280, 960);
    layout.add(1);

    check("a window alone has no edge to drag", layout.reach(1, Part::kRight) == Part::kNone, true);
    check("nor a corner", layout.reach(1, Part::kBottomRight) == Part::kNone, true);

    layout.add(2);
    layout.add(3);
    // 1 is the left half; 2 is the top right and 3 the bottom right.
    check("the left window's right edge is a divider",
          layout.reach(1, Part::kRight) == Part::kRight, true);
    check("its left edge is the screen's", layout.reach(1, Part::kLeft) == Part::kNone, true);
    check("its top and bottom are the screen's", layout.reach(1, Part::kBottom) == Part::kNone,
          true);
    check("a corner of it reaches only the divider",
          layout.reach(1, Part::kBottomRight) == Part::kRight, true);
    check("the top right window moves left and down",
          layout.reach(2, Part::kBottomLeft) == Part::kBottomLeft, true);
    check("and not up", layout.reach(2, Part::kTopLeft) == Part::kLeft, true);
    check("the bottom right window moves up", layout.reach(3, Part::kTop) == Part::kTop, true);
    check("a caption is not an edge", layout.reach(1, Part::kCaption) == Part::kNone, true);
    check("a window it does not hold reaches nothing", layout.reach(9, Part::kLeft) == Part::kNone,
          true);
  }

  if (failures) {
    printf("%d placement(s) were wrong.\n", failures);
    return 1;
  }

  printf("Window placement behaved.\n");
  return 0;
}

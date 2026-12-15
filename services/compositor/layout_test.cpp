/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Window placement tests
 *   Desktop Core Program
 **********************************************************/
#include "layout.h"

#include <stdio.h>
#include <vector>

// Window placement is policy, tested on the build machine without booting, as
// services/vfs/naming_test.cpp does.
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

// The windows together cover the screen exactly with no overlap, the defining property of tiling.
// Checked by area rather than by listing rectangles, so it covers arrangements not spelled out
// here.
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

void check(const char *what, uint32_t got, uint32_t wanted) {
  if (got != wanted) {
    printf("%s: window %u where %u was expected\n", what, got, wanted);
    ++failures;
  }
}

using desktop::compositor::Layout;
using desktop::compositor::Side;

// The arrangements the tests below share, each built the way a person would: a window opened as a
// tab beside another and then moved out of its stack.
void tile(Layout &layout, uint32_t window, uint32_t beside, Side side) {
  layout.add(window, beside);
  if (!layout.split(window, side)) {
    printf("window %u could not be split from %u\n", window, beside);
    ++failures;
  }
}

// 1 on the left and 2 on the right.
void halves(Layout &layout) {
  layout.add(1);
  tile(layout, 2, 1, Side::kRight);
}

// 1 on the left, 2 at the top right and 3 at the bottom right.
void thirds(Layout &layout) {
  halves(layout);
  tile(layout, 3, 2, Side::kBottom);
}

// 1, 2, 3 and 4 at the top left, top right, bottom right and bottom left.
void quarters(Layout &layout) {
  thirds(layout);
  tile(layout, 4, 1, Side::kBottom);
}
} // namespace

int main() {
  using desktop::compositor::Frame;
  using desktop::compositor::Part;
  using desktop::compositor::Rectangle;

  // One window, then a quarter of the screen each, built up one split at a time.
  {
    Layout layout;
    layout.resize(1280, 960);

    check("a window nothing placed", layout.areaOf(1), Rectangle{});
    check("and it is not held", layout.holds(1), false);

    layout.add(1);
    check("one window fills the screen", layout.areaOf(1), Rectangle{0, 0, 1280, 960});
    check("and it is held", layout.holds(1), true);
    covers("one window", layout, 1280, 960);

    tile(layout, 2, 1, Side::kRight);
    check("the first window takes the left", layout.areaOf(1), Rectangle{0, 0, 640, 960});
    check("and the second the right", layout.areaOf(2), Rectangle{640, 0, 640, 960});
    covers("two windows", layout, 1280, 960);

    tile(layout, 3, 2, Side::kBottom);
    check("the first window keeps the left", layout.areaOf(1), Rectangle{0, 0, 640, 960});
    check("the second takes the top right", layout.areaOf(2), Rectangle{640, 0, 640, 480});
    check("and the third the bottom right", layout.areaOf(3), Rectangle{640, 480, 640, 480});
    covers("three windows", layout, 1280, 960);

    tile(layout, 4, 1, Side::kBottom);
    check("the first window takes the top left", layout.areaOf(1), Rectangle{0, 0, 640, 480});
    check("the fourth the bottom left", layout.areaOf(4), Rectangle{0, 480, 640, 480});
    check("the second is still the top right", layout.areaOf(2), Rectangle{640, 0, 640, 480});
    check("and the third the bottom right", layout.areaOf(3), Rectangle{640, 480, 640, 480});
    covers("four windows", layout, 1280, 960);

    check("oldest to newest", layout.order(), std::vector<uint32_t>{1, 2, 3, 4});

    // Adding an existing window does nothing: nothing joins a stack, so nothing is hidden.
    layout.add(1, 2);
    check("adding a window twice", layout.order(), std::vector<uint32_t>{1, 2, 3, 4});
    check("and it stays where it was", layout.areaOf(1), Rectangle{0, 0, 640, 480});

    // A split may also put the new stack first.
    Layout other;
    other.resize(1280, 960);
    other.add(1);
    tile(other, 2, 1, Side::kLeft);
    check("a window moved left takes the left", other.areaOf(2), Rectangle{0, 0, 640, 960});
    tile(other, 3, 1, Side::kTop);
    check("and one moved up takes the top", other.areaOf(3), Rectangle{640, 0, 640, 480});
    check("of what it left", other.areaOf(1), Rectangle{640, 480, 640, 480});
    covers("splits before", other, 1280, 960);
  }

  // A stack is one area showing one of its windows. A new window joins the stack it is opened
  // beside, and nothing else moves.
  {
    Layout layout;
    layout.resize(1280, 960);
    halves(layout);

    layout.add(5, 1);
    check("a new window joins the stack beside it", layout.areaOf(5), Rectangle{0, 0, 640, 960});
    check("and the stack is not divided", layout.areaOf(1), Rectangle{0, 0, 640, 960});
    check("the other stack does not move", layout.areaOf(2), Rectangle{640, 0, 640, 960});
    check("the new window is shown", layout.shown(5), true);
    check("in place of the one it joined", layout.shown(1), false);
    check("its tabs in order", layout.tabs(1), std::vector<uint32_t>{1, 5});
    check("and either names the stack", layout.selected(1), 5u);
    check("each stack shows one window", layout.order(), std::vector<uint32_t>{5, 2});
    covers("a stack of two", layout, 1280, 960);

    layout.add(6, 5);
    check("tabs go on the end", layout.tabs(5), std::vector<uint32_t>{1, 5, 6});
    check("the tab after the last is the first", layout.neighbor(6, true), 1u);
    check("and before the first, the last", layout.neighbor(1, false), 6u);
    check("the tab after another", layout.neighbor(1, true), 5u);
    check("a window alone is its own neighbor", layout.neighbor(2, true), 2u);
    check("and one not held has none", layout.neighbor(9, true), 0u);

    layout.select(1);
    check("selecting a tab shows it", layout.shown(1), true);
    check("and hides the one shown", layout.shown(6), false);
    layout.select(9);
    check("selecting a window not held changes nothing", layout.selected(1), 1u);

    // Closing a hidden tab leaves the shown one; closing the shown one shows the tab that took its
    // place, or the one before it when it was last.
    check("closing a hidden tab", layout.remove(5), 1u);
    check("leaves the rest", layout.tabs(1), std::vector<uint32_t>{1, 6});
    check("closing the first, shown tab shows the next", layout.remove(1), 6u);
    layout.add(7, 6);
    check("closing the last, shown tab shows the one before", layout.remove(7), 6u);
    check("and the stack keeps its area", layout.areaOf(6), Rectangle{0, 0, 640, 960});
    check("closing a stack's last window", layout.remove(6), 0u);
    check("returns its area", layout.areaOf(2), Rectangle{0, 0, 1280, 960});
    check("removing a window not held", layout.remove(6), 0u);
  }

  // Only a window with company can move out of its stack, and what it leaves shows what a close
  // would have.
  {
    Layout layout;
    layout.resize(1280, 960);
    layout.add(1);
    check("a window alone cannot be split", layout.split(1, Side::kRight), false);
    check("and stays where it was", layout.areaOf(1), Rectangle{0, 0, 1280, 960});
    check("nor can one not held", layout.split(9, Side::kRight), false);

    layout.add(2, 1);
    layout.add(3, 1);
    layout.select(2);
    check("a hidden tab can be split", layout.split(3, Side::kBottom), true);
    check("and is shown in its stack", layout.shown(3), true);
    check("while its old stack shows what it did", layout.selected(1), 2u);
    check("which keeps the top", layout.areaOf(2), Rectangle{0, 0, 1280, 480});

    layout.add(4, 2);
    check("the shown tab split", layout.split(4, Side::kRight), true);
    check("leaves its neighbor shown", layout.selected(1), 2u);
    covers("after splits", layout, 1280, 960);
  }

  // The stack across each side of another, which Super and an arrow focuses: of several along an
  // edge, the one sharing most of it.
  {
    Layout layout;
    layout.resize(1280, 960);
    thirds(layout);
    layout.divide(2, Part::kBottom, 0, 300);

    check("right of the left half", layout.adjacent(1, Side::kRight), 3u);
    check("left of the top right", layout.adjacent(2, Side::kLeft), 1u);
    check("below the top right", layout.adjacent(2, Side::kBottom), 3u);
    check("above the bottom right", layout.adjacent(3, Side::kTop), 2u);
    check("a screen edge has nothing across it", layout.adjacent(1, Side::kLeft), 0u);
    check("nor does the top", layout.adjacent(2, Side::kTop), 0u);
    check("a window not held has nothing", layout.adjacent(9, Side::kRight), 0u);

    // A hidden tab answers for its stack, and the answer is the window shown across.
    layout.add(5, 3);
    layout.select(3);
    check("a stack is named by the window it shows", layout.adjacent(1, Side::kRight), 3u);
    check("from any of its tabs", layout.adjacent(5, Side::kLeft), 1u);

    Layout empty;
    empty.add(1);
    check("a screen with no size has no sides", empty.adjacent(1, Side::kRight), 0u);
  }

  // Moving a window: out of a stack it shares, then into the stack across from one it has alone.
  {
    Layout layout;
    layout.resize(1280, 960);
    layout.add(1);
    layout.add(2, 1);
    check("a window sharing its stack moves out", layout.move(2, Side::kRight), true);
    check("into a new stack on that side", layout.areaOf(2), Rectangle{640, 0, 640, 960});

    check("a window alone moves across", layout.move(2, Side::kLeft), true);
    check("into the stack there", layout.tabs(1), std::vector<uint32_t>{1, 2});
    check("shown", layout.shown(2), true);
    check("and its own stack is gone", layout.areaOf(1), Rectangle{0, 0, 1280, 960});
    covers("after a move across", layout, 1280, 960);

    layout.remove(2);
    check("a window alone with nothing across stays", layout.move(1, Side::kLeft), false);
    check("where it was", layout.areaOf(1), Rectangle{0, 0, 1280, 960});
    check("and a window not held goes nowhere", layout.move(9, Side::kLeft), false);
  }

  // Where a dragged window lands: a stack's caption joins it, the quarter nearest an edge takes
  // that half, and the middle floats.
  {
    using desktop::compositor::Drop;

    Layout layout;
    layout.resize(1280, 960);
    halves(layout);
    layout.add(3, 2);

    auto into = layout.dropAt(3, 320, 10);
    check("a stack's caption joins it", into.into, true);
    check("the stack it names", into.beside, 1u);
    check("showing the whole stack", into.area, Rectangle{0, 0, 640, 960});
    auto middle = layout.dropAt(3, 320, 480);
    check("the middle of a stack floats", middle.floats && middle.beside == 0, true);
    check("as does its own", layout.dropAt(3, 960, 480).floats, true);
    check("and floating is not a drop into the tree", layout.drop(3, middle), false);

    auto left = layout.dropAt(3, 40, 480);
    check("near the left edge", left.into == false && left.side == Side::kLeft, true);
    check("takes the left half", left.area, Rectangle{0, 0, 320, 960});
    auto bottom = layout.dropAt(3, 320, 900);
    check("near the bottom", bottom.into == false && bottom.side == Side::kBottom, true);
    check("takes the bottom half", bottom.area, Rectangle{0, 480, 640, 480});
    check("nearest edge as a share of the extent", layout.dropAt(3, 600, 700).side == Side::kRight,
          true);

    check("its own stack as a tab is nowhere", layout.dropAt(3, 960, 10) == Drop{}, true);
    auto out = layout.dropAt(3, 1260, 480);
    check("but its own stack's edge is somewhere", out.beside == 3u && !out.into, true);
    check("off the screen is nowhere", layout.dropAt(3, 2000, 480) == Drop{}, true);
    check("the stack at a point", layout.at(320, 480), 1u);
    check("names the window it shows", layout.at(960, 100), 3u);
    check("and off the screen there is none", layout.at(1300, 100), 0u);
    auto unheld = layout.dropAt(9, 320, 10);
    check("a window not held, as a floating one is, can join", unheld.beside == 1u, true);
    check("a window no one names goes nowhere", layout.dropAt(0, 320, 10) == Drop{}, true);

    // Dropped into the left stack: it joins as the shown tab and leaves its own.
    check("a drop into a stack", layout.drop(3, into), true);
    check("joins it", layout.tabs(1), std::vector<uint32_t>{1, 3});
    check("shown", layout.shown(3), true);
    check("and leaves its own", layout.tabs(2), std::vector<uint32_t>{2});

    // Dropped at the edge of the right stack: a new stack there.
    auto edge = layout.dropAt(3, 960, 940);
    check("a drop at an edge", layout.drop(3, edge), true);
    check("makes a stack on that side", layout.areaOf(3), Rectangle{640, 480, 640, 480});
    check("of the one it was dropped on", layout.areaOf(2), Rectangle{640, 0, 640, 480});
    covers("after drops", layout, 1280, 960);

    check("alone, its own stack is nowhere", layout.dropAt(3, 700, 940) == Drop{}, true);
    check("a drop to nowhere", layout.drop(3, Drop{}), false);

    // A floating window dropped into the tree joins it.
    check("a window not held can be dropped in", layout.drop(8, layout.dropAt(8, 960, 10)), true);
    check("and is then held, shown", layout.shown(8), true);
    layout.remove(8);

    // Leaving a stack empty returns its area before the window lands.
    auto across = layout.dropAt(3, 20, 480);
    check("a window dropped from a stack it had alone", layout.drop(3, across), true);
    check("lands beside the target", layout.areaOf(3), Rectangle{0, 0, 320, 960});
    check("whose stack took the area it left", layout.areaOf(2), Rectangle{640, 0, 640, 960});
    covers("after a stack emptied", layout, 1280, 960);
  }

  // A window opened beside nothing the layout holds, such as an overlay, joins the largest stack,
  // the newest of equals.
  {
    Layout layout;
    layout.resize(1280, 960);
    thirds(layout);
    layout.add(5);
    check("joins the largest stack", layout.tabs(1), std::vector<uint32_t>{1, 5});
    layout.add(6, 42);
    check("as does one beside a window not held", layout.tabs(1), std::vector<uint32_t>{1, 5, 6});

    Layout even;
    even.resize(1280, 960);
    halves(even);
    even.add(5);
    check("of equals, the newest", even.tabs(2), std::vector<uint32_t>{2, 5});
  }

  // Closing windows exactly undoes opening them: a window's area returns to what it was split from,
  // and the rest of the screen stays put.
  {
    Layout layout;
    layout.resize(1280, 960);
    quarters(layout);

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

  // A window closing in the middle returns its area to its own half, not the whole screen.
  {
    Layout layout;
    layout.resize(1280, 960);
    quarters(layout);

    layout.remove(2);
    check("the third window takes the whole right", layout.areaOf(3), Rectangle{640, 0, 640, 960});
    check("and the left is still two windows", layout.areaOf(1), Rectangle{0, 0, 640, 480});
    check("both of them", layout.areaOf(4), Rectangle{0, 480, 640, 480});
    covers("after one of four closed", layout, 1280, 960);
  }

  {
    Layout layout;
    halves(layout);

    // A zero-sized screen places nothing. The compositor may ask before the display has reported a
    // size, and telling a window it is 0x0 is better than giving it an invented rectangle.
    check("a screen with no size", layout.areaOf(1), Rectangle{});
    check("but the windows are held", layout.holds(2), true);

    layout.resize(800, 600);
    check("and once it has one", layout.areaOf(1), Rectangle{0, 0, 400, 600});

    layout.resize(1920, 1080);
    check("a screen that changed size", layout.areaOf(1), Rectangle{0, 0, 960, 1080});
    check("and the window beside it", layout.areaOf(2), Rectangle{960, 0, 960, 1080});
    covers("a screen that changed size", layout, 1920, 1080);
  }

  // An odd-sized screen is divided exactly rather than evenly: whatever one side rounds off, the
  // other gets, so no column belongs to neither.
  {
    Layout layout;
    layout.resize(1281, 961);
    thirds(layout);
    check("an odd screen divides exactly", layout.areaOf(1), Rectangle{0, 0, 640, 961});
    check("with the remainder on the other side", layout.areaOf(2), Rectangle{640, 0, 641, 480});
    check("in both directions", layout.areaOf(3), Rectangle{640, 480, 641, 481});
    covers("an odd screen", layout, 1281, 961);
  }

  // Dividers are what users can move. Dragging an edge that is a divider changes how two windows
  // share space; dragging a screen edge changes nothing.
  {
    Layout layout;
    layout.resize(1280, 960);
    halves(layout);

    layout.divide(1, Part::kRight, 800, 0);
    check("a divider dragged right", layout.areaOf(1), Rectangle{0, 0, 800, 960});
    check("gives the other window the rest", layout.areaOf(2), Rectangle{800, 0, 480, 960});
    covers("after a divider moved", layout, 1280, 960);

    // The same divider from the other side: the second window's left edge.
    layout.divide(2, Part::kLeft, 300, 0);
    check("and from the other side", layout.areaOf(1), Rectangle{0, 0, 300, 960});
    check("the window on the right grows", layout.areaOf(2), Rectangle{300, 0, 980, 960});

    // Screen edges are not dividers.
    layout.divide(1, Part::kLeft, 200, 0);
    check("dragging the screen's left edge", layout.areaOf(1), Rectangle{0, 0, 300, 960});
    layout.divide(1, Part::kTop, 0, 200);
    check("or its top", layout.areaOf(1), Rectangle{0, 0, 300, 960});
    layout.divide(2, Part::kRight, 900, 0);
    check("or its right", layout.areaOf(2), Rectangle{300, 0, 980, 960});

    // Neither side may shrink below what a frame needs.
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

  // A corner moves one divider in each direction; a window has at most one of each.
  {
    Layout layout;
    layout.resize(1280, 960);
    quarters(layout);

    // The second window's bottom-left corner: the vertical divider down the middle and the
    // horizontal one across the right half.
    layout.divide(2, Part::kBottomLeft, 500, 300);
    check("a corner moves the divider beside it", layout.areaOf(2), Rectangle{500, 0, 780, 300});
    check("and the one under it", layout.areaOf(3), Rectangle{500, 300, 780, 660});
    check("the windows on the left follow", layout.areaOf(1), Rectangle{0, 0, 500, 480});
    check("both of them", layout.areaOf(4), Rectangle{0, 480, 500, 480});
    covers("after a corner moved", layout, 1280, 960);
  }

  // A moved divider is stored as a fraction of the screen rather than a position, so a resized
  // screen keeps the arrangement rather than the pixels.
  {
    Layout layout;
    layout.resize(1000, 800);
    halves(layout);

    layout.divide(1, Part::kRight, 700, 0);
    layout.resize(2000, 800);
    check("a divider follows the screen", layout.areaOf(1), Rectangle{0, 0, 1400, 800});
    covers("a screen that grew", layout, 2000, 800);

    // Until the screen is too small for its position; then it stops as far as the window on the
    // other side allows.
    layout.resize(2 * Frame::kMinimumWidth + 40, 800);
    check("a screen that shrank holds it", layout.areaOf(2),
          Rectangle{Frame::kMinimumWidth + 40, 0, Frame::kMinimumWidth, 800});
    covers("a screen that shrank", layout, 2 * Frame::kMinimumWidth + 40, 800);

    // A screen too small for both keeps them on screen.
    layout.resize(100, 60);
    covers("a screen too small for either", layout, 100, 60);
  }

  // What a drag on an edge would move, which decides whether it shows a resize cursor. A screen
  // edge moves nothing; a corner with one divider moves that one.
  {
    Layout layout;
    layout.resize(1280, 960);
    layout.add(1);

    check("a window alone has no edge to drag", layout.reach(1, Part::kRight) == Part::kNone, true);
    check("nor a corner", layout.reach(1, Part::kBottomRight) == Part::kNone, true);

    tile(layout, 2, 1, Side::kRight);
    tile(layout, 3, 2, Side::kBottom);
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

  // A kept stack collapses when its last window leaves: its space goes to its neighbor, its edge
  // stops being a divider, and a window placed in it again takes back the share it had.
  {
    using desktop::compositor::Layout;
    using desktop::compositor::Part;
    using desktop::compositor::Side;
    Layout layout;
    layout.resize(1000, 800);
    layout.add(1);
    layout.add(2, 1);
    layout.split(2, Side::kRight);
    layout.divide(2, Part::kLeft, 300, 0);
    auto right = layout.stack(2);
    check("a stack has an identifier", right != 0 && right != layout.stack(1), true);

    layout.keep(right, true);
    layout.remove(2);
    check("a kept stack outlives its last window", layout.collapsed(right), true);
    check("and is still in the tree", layout.stacks().size() == 2, true);
    check("the stack beside it takes the screen", layout.areaOf(1), {0, 0, 1000, 800});
    covers("one window covers the screen beside a collapsed stack", layout, 1000, 800);
    check("the collapsed stack's edge is not a divider",
          layout.reach(1, Part::kRight) == Part::kNone, true);
    check("nor is it focused across", layout.adjacent(1, Side::kRight) == 0, true);
    check("or dropped on", layout.dropAt(3, 900, 400).beside == 1, true);

    check("a window placed in it", layout.place(3, right), true);
    check("brings it back at its old share", layout.areaOf(3), {300, 0, 700, 800});
    check("beside the stack that had its space", layout.areaOf(1), {0, 0, 300, 800});
    check("a window cannot be placed twice", layout.place(3, right), false);
    check("nor in a stack that does not exist", layout.place(4, 999), false);

    layout.remove(3);
    layout.keep(right, false);
    check("a collapsed stack no longer kept goes", layout.stacks().size() == 1, true);
    check("one not kept goes with its last window", layout.place(5, right), false);
  }

  // Every stack can be collapsed. The first window goes back to the one that had the most room.
  {
    using desktop::compositor::Layout;
    using desktop::compositor::Side;
    Layout layout;
    layout.resize(1000, 800);
    layout.add(1);
    layout.add(2, 1);
    layout.split(2, Side::kRight);
    layout.divide(2, desktop::compositor::Part::kLeft, 300, 0);
    for (auto stack : layout.stacks()) {
      layout.keep(stack, true);
    }
    auto wide = layout.stack(2);
    layout.remove(1);
    layout.remove(2);
    check("nothing is on screen", layout.order().empty(), true);
    layout.add(3);
    check("the widest stack takes a new window", layout.stack(3) == wide, true);
    check("and the screen", layout.areaOf(3), {0, 0, 1000, 800});
  }

  // A shape saved from one layout restores the same tree, every stack collapsed and kept.
  {
    using desktop::compositor::Layout;
    using desktop::compositor::Side;
    Layout layout;
    layout.resize(1000, 800);
    layout.add(1);
    layout.add(2, 1);
    layout.add(3, 1);
    layout.split(2, Side::kRight);
    layout.split(3, Side::kBottom);
    layout.divide(2, desktop::compositor::Part::kLeft, 600, 0);
    auto areas = std::vector{layout.areaOf(1), layout.areaOf(2), layout.areaOf(3)};
    auto stacks = std::vector{layout.stack(1), layout.stack(2), layout.stack(3)};
    auto shape = layout.shape();

    Layout restored;
    restored.resize(1000, 800);
    check("a shape restores into an empty layout", restored.restore(*shape), true);
    check("with every stack collapsed", restored.order().empty(), true);
    for (size_t index = 0; index < stacks.size(); ++index) {
      restored.place(static_cast<uint32_t>(10 + index), stacks[index]);
    }
    check("the first stack is where it was", restored.areaOf(10), areas[0]);
    check("the second", restored.areaOf(11), areas[1]);
    check("the third", restored.areaOf(12), areas[2]);
    check("a layout holding windows is not replaced", restored.restore(*shape), false);

    Layout::Shape twice;
    twice.ratio = Layout::kRatioUnit / 2;
    twice.first = std::make_unique<Layout::Shape>();
    twice.first->stack = 4;
    twice.second = std::make_unique<Layout::Shape>();
    twice.second->stack = 4;
    check("a stack named twice is refused", Layout().restore(twice), false);
    twice.second->stack = 5;
    twice.ratio = 0;
    check("so is a ratio at an end", Layout().restore(twice), false);
    twice.ratio = Layout::kRatioUnit / 3;
    Layout fresh;
    check("a good shape is taken", fresh.restore(twice), true);
    fresh.add(6);
    check("a new stack after it has a new identifier", fresh.stack(6) == 4 || fresh.stack(6) == 5,
          true);
    fresh.add(7, 6);
    fresh.split(7, Side::kLeft);
    check("and a split makes one past them", fresh.stack(7) > 5, true);
  }

  // A window arriving fills an empty screen, goes beside the only stack on screen, and with two or
  // more joins the stack beside it as a tab.
  {
    using desktop::compositor::Layout;
    using desktop::compositor::Side;
    Layout layout;
    layout.resize(1000, 800);
    layout.arrive(1);
    check("the first window fills the screen", layout.areaOf(1), {0, 0, 1000, 800});
    layout.add(2, 1);
    layout.select(1);
    layout.arrive(3, 1);
    check("the next goes on the right", layout.areaOf(3), {500, 0, 500, 800});
    check("halving the only stack", layout.areaOf(1), {0, 0, 500, 800});
    check("which keeps its tabs", layout.tabs(1), std::vector<uint32_t>{1, 2});
    check("and the one it showed", layout.shown(1), true);
    layout.arrive(4, 3);
    check("with two on screen, the next is a tab beside", layout.tabs(3),
          std::vector<uint32_t>{3, 4});
    layout.arrive(5, 9);
    check("or of the largest stack, beside none", layout.stacks().size() == 2, true);
    layout.arrive(5, 1);
    check("arriving twice does nothing", layout.tabs(5).size() == 3, true);
    covers("arrivals", layout, 1000, 800);

    Layout tall;
    tall.resize(600, 900);
    tall.arrive(1);
    tall.arrive(2, 9);
    check("on a screen taller than wide, the next goes below, beside none too", tall.areaOf(2),
          {0, 450, 600, 450});

    Layout narrow;
    narrow.resize(2 * Frame::kMinimumWidth - 1, Frame::kMinimumHeight * 3 / 2);
    narrow.arrive(1);
    narrow.arrive(2, 1);
    check("without room for two, the next is a tab", narrow.tabs(1), std::vector<uint32_t>{1, 2});
  }

  // A window arriving beside the only stack on screen takes a collapsed stack across the split
  // above it, rather than dividing the screen again.
  {
    using desktop::compositor::Layout;
    using desktop::compositor::Part;
    using desktop::compositor::Side;
    Layout layout;
    layout.resize(1000, 800);
    layout.arrive(1);
    layout.arrive(2, 1);
    layout.divide(2, Part::kLeft, 600, 0);
    auto right = layout.stack(2);
    layout.keep(right, true);
    layout.remove(2);
    layout.arrive(3, 1);
    check("the collapsed stack takes it", layout.stack(3) == right, true);
    check("at its old share", layout.areaOf(3), {600, 0, 400, 800});
    check("and no stack is made", layout.stacks().size() == 2, true);

    // Of several collapsed there, the one with the largest share.
    layout.add(4, 3);
    layout.split(4, Side::kBottom);
    layout.divide(4, Part::kTop, 300, 300);
    auto lower = layout.stack(4);
    layout.keep(lower, true);
    layout.remove(3);
    layout.remove(4);
    layout.arrive(5, 1);
    check("the larger of two collapsed stacks takes it", layout.stack(5) == lower, true);
    check("and the right of the screen", layout.areaOf(5), {600, 0, 400, 800});
  }

  if (failures) {
    printf("%d placement(s) were wrong.\n", failures);
    return 1;
  }

  printf("Window placement behaved.\n");
  return 0;
}

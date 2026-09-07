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
} // namespace

int main() {
  using desktop::compositor::Frame;
  using desktop::compositor::Layout;
  using desktop::compositor::Rectangle;

  {
    Layout layout;
    layout.resize(1280, 960);

    check("a window nothing placed", layout.areaOf(1), Rectangle{});
    check("and it is not held", layout.holds(1), false);

    layout.add(1);
    check("one window fills the screen", layout.areaOf(1), Rectangle{0, 0, 1280, 960});
    check("and it is held", layout.holds(1), true);
    check("and it arrives maximized", layout.maximized(1), true);

    // A window arrives filling the screen and the most recent covers the rest. The order is what
    // decides which one is seen, not the rectangles.
    layout.add(2);
    check("a second window fills it too", layout.areaOf(2), Rectangle{0, 0, 1280, 960});
    check("and the first still does", layout.areaOf(1), Rectangle{0, 0, 1280, 960});
    check("newest on top", layout.order(), std::vector<uint32_t>{1, 2});

    // Adding one that is here does nothing. Raising is a decision nothing has asked for yet, and
    // making it silently here would be this class having an opinion it was not given.
    layout.add(1);
    check("adding a window twice", layout.order(), std::vector<uint32_t>{1, 2});

    layout.remove(2);
    check("what is left after a removal", layout.order(), std::vector<uint32_t>{1});
    check("a removed window is placed nowhere", layout.areaOf(2), Rectangle{});
    layout.remove(2);
    check("removing one twice", layout.order(), std::vector<uint32_t>{1});
  }

  {
    Layout layout;
    layout.add(1);

    // A screen of no size places nothing. The compositor asks before the display has answered, and
    // a window told it was zero by zero is better than one told a rectangle nobody has.
    check("a screen with no size", layout.areaOf(1), Rectangle{});

    layout.resize(800, 600);
    check("and once it has one", layout.areaOf(1), Rectangle{0, 0, 800, 600});

    layout.resize(1920, 1080);
    check("a screen that changed size", layout.areaOf(1), Rectangle{0, 0, 1920, 1080});
  }

  // A window somebody dragged keeps what it was given, and stops following the screen.
  {
    Layout layout;
    layout.resize(1280, 960);
    layout.add(1);

    layout.place(1, {100, 80, 400, 300});
    check("a window that was placed", layout.areaOf(1), Rectangle{100, 80, 400, 300});
    check("is no longer maximized", layout.maximized(1), false);

    // Held inside the screen rather than clipped by it: a window whose caption went off the top is
    // a window nobody can take hold of again.
    layout.place(1, {1200, 900, 400, 300});
    check("a window dragged off the edge", layout.areaOf(1), Rectangle{880, 660, 400, 300});

    // And never smaller than the minimum, whichever edge was pulled.
    layout.place(1, {100, 80, 1, 1});
    check("a window shrunk past the minimum", layout.areaOf(1),
          Rectangle{100, 80, Frame::kMinimumWidth, Frame::kMinimumHeight});

    // Nor larger than the screen.
    layout.place(1, {0, 0, 5000, 5000});
    check("a window larger than the screen", layout.areaOf(1), Rectangle{0, 0, 1280, 960});

    layout.place(1, {100, 80, 400, 300});
    layout.resize(450, 350);
    check("a screen that shrank holds it", layout.areaOf(1), Rectangle{50, 50, 400, 300});

    layout.place(1, {100, 80, 400, 300});
    check("placing a window nothing holds", layout.areaOf(2), Rectangle{});
    layout.place(2, {0, 0, 100, 100});
    check("changes nothing", layout.areaOf(2), Rectangle{});
  }

  // Maximizing fills the screen and remembers what to give back.
  {
    Layout layout;
    layout.resize(1280, 960);
    layout.add(1);

    layout.place(1, {100, 80, 400, 300});
    layout.maximize(1, true);
    check("a maximized window fills the screen", layout.areaOf(1), Rectangle{0, 0, 1280, 960});
    check("and says so", layout.maximized(1), true);

    layout.maximize(1, false);
    check("restoring gives back what it had", layout.areaOf(1), Rectangle{100, 80, 400, 300});

    // A window that arrived maximized and was never moved still has something to restore to: a
    // button that did nothing would be worse than one that picks a shape.
    Layout fresh;
    fresh.resize(1280, 960);
    fresh.add(1);
    fresh.maximize(1, false);
    check("restoring one nobody moved is not maximized", fresh.maximized(1), false);
    check("and it is somewhere inside the screen",
          Rectangle{0, 0, 1280, 960}.holds(fresh.areaOf(1)), true);
    check("and smaller than it", fresh.areaOf(1) != Rectangle{0, 0, 1280, 960}, true);

    // A maximized window still follows the screen.
    layout.maximize(1, true);
    layout.resize(800, 600);
    check("a maximized window follows the screen", layout.areaOf(1), Rectangle{0, 0, 800, 600});
  }

  if (failures) {
    printf("%d placement(s) were wrong.\n", failures);
    return 1;
  }

  printf("Window placement behaved.\n");
  return 0;
}

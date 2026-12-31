/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Workspace swipe tests
 *   Desktop Core Program
 **********************************************************/
#include "swipe.h"

#include <cmath>
#include <stdio.h>

namespace {
using desktop::compositor::WorkspaceSwipe;

int failures = 0;

void check(const char *what, bool held) {
  if (!held) {
    printf("%s\n", what);
    ++failures;
  }
}

bool near(double a, double b) { return std::abs(a - b) < 1e-6; }
} // namespace

int main() {
  constexpr auto kSpan = WorkspaceSwipe::kSpan;

  // The workspaces go as far as the fingers do, in either direction, and no further than the one
  // beside.
  WorkspaceSwipe middle(0, true, true);
  check("a swipe follows the fingers", near(middle.moved(kSpan / 4), 0.25));
  check("and back again", near(middle.moved(-kSpan / 4), -0.25));
  check("a swipe stops at the next workspace", near(middle.moved(kSpan * 3), 1));
  check("and at the one before", near(middle.moved(-kSpan * 3), -1));

  // With none beyond, the workspace gives a little and never lets go.
  WorkspaceSwipe last(0, true, false);
  auto pulled = last.moved(kSpan / 10);
  check("an edge gives less than the fingers go", pulled > 0 && pulled < 0.1);
  check("and more the farther they go", last.moved(kSpan) > pulled);
  check("up to a limit", last.moved(kSpan * 100) < WorkspaceSwipe::kGive);
  check("while the other side follows as ever", near(last.moved(-kSpan / 4), -0.25));

  // Slowly, the workspace mostly shown is settled on.
  check("less than half goes back", middle.lifted(kSpan * 0.4, 0).step == 0);
  check("more than half goes on", middle.lifted(kSpan * 0.6, 0).step == 1);
  check("in either direction", middle.lifted(-kSpan * 0.6, 0).step == -1);

  // A flick goes on however short it was, but not a twitch, and one turned back returns.
  auto fast = 4 * WorkspaceSwipe::kFlickSpeed;
  check("a flick goes on", middle.lifted(8, fast).step == 1);
  check("the way it went", middle.lifted(-8, -fast).step == -1);
  check("a twitch does not", middle.lifted(1, fast).step == 0);
  check("a swipe turned back returns", middle.lifted(kSpan * 0.7, -fast).step == 0);
  check("and nothing goes past the last", last.lifted(8, fast).step == 0);
  check("nor does a slow pull", last.lifted(kSpan * 5, 0).step == 0);

  // Begun while the last slide is still settling, it goes on from there, and a second flick goes
  // one further.
  WorkspaceSwipe again(-0.3, true, true);
  check("a swipe begins where the workspace is", near(again.moved(0), -0.3));
  check("a second flick goes on", again.lifted(8, fast).step == 1);
  check("a touch leaves it going where it was", again.lifted(0, 0).step == 0);

  // The rest of the way starts at the fingers' speed, within limits.
  auto slow = middle.lifted(kSpan * 0.6, 1).duration;
  auto quick = middle.lifted(kSpan * 0.6, 500).duration;
  auto matched = middle.lifted(kSpan * 0.6, kSpan * 6).duration;
  check("a slow swipe settles in the longest time", slow == WorkspaceSwipe::kLongest);
  check("a quick one in no less than the shortest", quick == WorkspaceSwipe::kShortest);
  check("and between them at the fingers' speed",
        std::llabs(static_cast<long long>(matched) - 200'000) < 2);

  if (failures) {
    printf("%d swipe decision(s) were wrong.\n", failures);
    return 1;
  }
  printf("Swipes behaved.\n");
  return 0;
}

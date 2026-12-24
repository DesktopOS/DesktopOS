/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The camera service's bookkeeping
 *   Desktop Camera Service
 **********************************************************/
#include "item.h"
#include "pool.h"

#include <cstdio>

// The camera service on the build machine: which pictures a program that is early, on time or late
// is given, and what the bar says of the programs using a camera.
namespace {
using namespace desktop;
using namespace desktop::cameras;

int failures = 0;

void check(bool okay, const char *what) {
  if (!okay) {
    printf("check failed: %s\n", what);
    ++failures;
  }
}

void fill(Pool &pool, uint64_t sequence) {
  auto place = pool.place();
  pool.filled({place, 1, sequence, sequence});
}

void testPool() {
  Pool pool;
  check(!pool.waiting(), "a new pool has no picture");
  fill(pool, 0);
  auto first = pool.take();
  check((first.sequence == 0) && !pool.waiting(), "a picture is taken once");

  // While the first is read, more come than there are places for.
  for (uint64_t sequence = 1; sequence <= 5; ++sequence) {
    check(pool.place() != first.place, "the picture being read is not written over");
    fill(pool, sequence);
  }
  pool.giveBack();
  check(pool.take().sequence == 4, "a late program is given the latest pictures, in order");
  pool.giveBack();
  check(pool.take().sequence == 5, "a late program is given the last picture");
  pool.giveBack();
  check(!pool.waiting(), "nothing is given twice");

  // Giving back twice frees one place, not two.
  pool.giveBack();
  fill(pool, 6);
  fill(pool, 7);
  check(pool.take().sequence == 6, "a program on time misses nothing");
}

void testItem() {
  check(!stateOf({}, {}, false).shown, "a camera nobody uses is not on the bar");
  std::vector<Use> uses{{"/User/Apps/Chromium/Chromium", "Webcam"},
                        {"/User/Apps/Chromium/Chromium", "Webcam"},
                        {"Camera", "Webcam"}};
  auto state = stateOf(uses, {}, false);
  check(state.shown && (state.tooltip == "Camera in use by Chromium, Camera"),
        "the tooltip names each program once");
  check((state.menus.size() == 1) && (state.menus[0].entries.size() == 2) &&
            (state.menus[0].entries[0].label == "Chromium") &&
            (state.menus[0].entries[0].detail == "Webcam") && !state.menus[0].entries[0].enabled,
        "the menu names each program and its camera");
  state = stateOf({}, uses, true);
  check(state.shown && (state.tooltip == "Camera was used by Chromium, Camera"),
        "a camera just used is still named");
  check(!stateOf({}, uses, false).shown, "a camera used a while ago is not on the bar");
}
} // namespace

int main() {
  testPool();
  testItem();
  if (!failures) {
    printf("Camera service tests passed.\n");
  }
  return failures ? 1 : 0;
}

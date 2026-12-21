/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Program band tests
 *   Desktop Core Program
 **********************************************************/
#include "bands.h"

#include <stdio.h>

namespace {

using desktop::compositor::Bands;
using Band = Bands::Band;
using Program = Bands::Program;

int failures = 0;

void check(bool condition, const char *what) {
  if (!condition) {
    fprintf(stderr, "FAIL: %s\n", what);
    ++failures;
  }
}

constexpr uint64_t kEditor = 1, kBrowser = 2, kPlayer = 3;
constexpr uint64_t kSecond = 1'000'000;

// Whether `changed` says exactly that `session` went to `band`.
bool says(const std::vector<std::pair<uint64_t, Band>> &changed, uint64_t session, Band band) {
  return (changed.size() == 1) && (changed[0].first == session) && (changed[0].second == band);
}

void testBands() {
  Bands bands;
  Program both[] = {{kEditor, true, true}, {kBrowser, false, true}};
  auto changed = bands.update(both, kSecond);
  check(changed.size() == 2, "both programs are ranked as they open windows");
  check(changed[0] == std::pair{kEditor, Band::kFocused}, "the focused program");
  check(changed[1] == std::pair{kBrowser, Band::kVisible}, "a program showing a window");
  check(bands.update(both, 2 * kSecond).empty(), "nothing changes while nothing does");
  check(!bands.nextDue(), "nothing is due while every program shows");

  Program hidden[] = {{kEditor, true, true}, {kBrowser, false, false}};
  check(says(bands.update(hidden, 3 * kSecond), kBrowser, Band::kBackground),
        "a program whose windows are all hidden");
  check(bands.nextDue() == 3 * kSecond + Bands::kLongHidden, "when it falls further");
  check(bands.update(hidden, 3 * kSecond + Bands::kLongHidden - 1).empty(),
        "not long hidden before its time");
  check(says(bands.update(hidden, 3 * kSecond + Bands::kLongHidden), kBrowser, Band::kLongHidden),
        "long hidden once its windows have gone unseen long enough");
  check(!bands.nextDue(), "nothing more is due");

  check(says(bands.update(both, 4 * kSecond + Bands::kLongHidden), kBrowser, Band::kVisible),
        "shown again");
  check(says(bands.update(hidden, 5 * kSecond + Bands::kLongHidden), kBrowser, Band::kBackground),
        "hidden again starts the time over");
  check(bands.nextDue() == 5 * kSecond + 2 * Bands::kLongHidden, "from when it was hidden again");
}

void testFocus() {
  Bands bands;
  Program editor[] = {{kEditor, true, true}, {kBrowser, false, true}};
  bands.update(editor, kSecond);
  Program browser[] = {{kEditor, false, true}, {kBrowser, true, true}};
  auto changed = bands.update(browser, 2 * kSecond);
  check(changed.size() == 2, "the focus moving changes both programs");

  // A focused window on a workspace that is not shown still has the focus.
  Program away[] = {{kEditor, false, false}, {kBrowser, true, false}};
  changed = bands.update(away, 3 * kSecond);
  check(says(changed, kEditor, Band::kBackground), "only the unfocused program falls");
  check(bands.nextDue() == 3 * kSecond + Bands::kLongHidden, "only it falls further");
}

void testGone() {
  Bands bands;
  Program three[] = {{kEditor, true, true}, {kBrowser, false, false}, {kPlayer, false, true}};
  bands.update(three, kSecond);
  Program two[] = {{kEditor, true, true}, {kPlayer, false, true}};
  check(says(bands.update(two, 2 * kSecond), kBrowser, Band::kNone),
        "a program whose last window closed has no band");
  check(!bands.nextDue(), "and nothing due");
  Program again[] = {{kEditor, true, true}, {kBrowser, false, false}, {kPlayer, false, true}};
  check(says(bands.update(again, 3 * kSecond), kBrowser, Band::kBackground),
        "a program opening a window again is ranked again");
}
} // namespace

int main() {
  testBands();
  testFocus();
  testGone();
  if (failures) {
    fprintf(stderr, "%d failure(s)\n", failures);
    return 1;
  }
  printf("Program bands: all passed\n");
  return 0;
}

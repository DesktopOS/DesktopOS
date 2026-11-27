/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include "keeping.h"

#include <cstdio>

// When the Audio service holds the machine awake, on the build machine.
namespace {
int failures = 0;

void check(bool okay, const char *what) {
  if (!okay) {
    printf("check failed: %s\n", what);
    ++failures;
  }
}
} // namespace

int main() {
  using desktop::audio::Keeping;
  constexpr auto kQuiet = Keeping::kQuiet;

  Keeping keeping;
  check(keeping.reason().empty(), "nothing played holds nothing");
  check(!keeping.period({}, 1) && keeping.reason().empty(), "silence holds nothing");

  std::string viewer[] = {"Viewer"};
  check(keeping.period(viewer, 10) && keeping.reason() == "playing sound from Viewer",
        "sound holds, naming who played it");
  check(!keeping.period(viewer, 11), "more of the same changes nothing");
  check(!keeping.period({}, 11 + kQuiet - 1) && keeping.reason() == "playing sound from Viewer",
        "a short silence keeps the hold");

  std::string both[] = {"Viewer", "Music"};
  keeping.period(both, 20 + kQuiet);
  check(keeping.reason() == "playing sound from Music and Viewer",
        "two programs are named in order");
  std::string third[] = {"Chromium"};
  keeping.period(third, 30 + kQuiet);
  check(keeping.reason() == "playing sound from Chromium, Music and Viewer",
        "three are listed with commas");

  keeping.period(third, 21 + 2 * kQuiet);
  check(keeping.reason() == "playing sound from Chromium",
        "a program quiet for long enough is dropped");
  keeping.period({}, 30 + 3 * kQuiet);
  check(keeping.reason().empty(), "and once all are quiet nothing is held");

  keeping.period(viewer, 40 + 3 * kQuiet);
  check(keeping.stopped() && keeping.reason().empty() && !keeping.stopped(),
        "stopping releases at once");

  std::vector<std::string> many;
  for (int index = 0; index < 20; ++index) {
    many.push_back("/User/Apps/Program" + std::to_string(index) + "/Program");
  }
  keeping.period(many, 50 + 3 * kQuiet);
  check(keeping.reason() == "playing sound from 20 programs",
        "a list too long for a reason is counted instead");

  if (failures) {
    printf("%d check(s) failed.\n", failures);
    return 1;
  }
  printf("Keeping the machine awake for sound behaved.\n");
  return 0;
}

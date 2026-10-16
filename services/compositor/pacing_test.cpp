/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   GPU pass pacing tests
 *   Desktop Core Program
 **********************************************************/
#include "pacing.h"

#include <stdio.h>

namespace {

int failures = 0;

void check(const char *what, bool held) {
  if (!held) {
    printf("%s\n", what);
    ++failures;
  }
}
} // namespace

int main() {
  using desktop::compositor::Pacing;
  constexpr uint64_t kShown = 1'000'000;
  constexpr uint64_t kDeadline = kShown + Pacing::kPeriod - Pacing::kMargin;

  {
    Pacing pacing;
    check("with nothing shown a pass starts at once", pacing.start(5000) == 5000);
  }

  {
    Pacing pacing;
    pacing.shown(kShown);
    check("damage as a present is shown waits for the next refresh's deadline",
          pacing.start(kShown) == kDeadline);
    check("damage just before the deadline waits for it", pacing.start(kDeadline - 1) == kDeadline);
    check("damage at the deadline starts at once", pacing.start(kDeadline) == kDeadline);
    check("damage after the deadline waits for the refresh after",
          pacing.start(kDeadline + 1) == kDeadline + Pacing::kPeriod);
    check("refreshes are predicted past ones with nothing shown",
          pacing.start(kShown + 5 * Pacing::kPeriod) ==
              kShown + 6 * Pacing::kPeriod - Pacing::kMargin);
    check("an old present predicts nothing",
          pacing.start(kShown + Pacing::kTrusted + 1) == kShown + Pacing::kTrusted + 1);
    check("a clock before the present predicts nothing", pacing.start(kShown - 1) == kShown - 1);

    pacing.clear();
    check("clearing forgets the present", pacing.start(kShown) == kShown);
  }

  if (failures) {
    printf("%d pacing checks failed\n", failures);
    return 1;
  }
  printf("pacing checks passed\n");
  return 0;
}

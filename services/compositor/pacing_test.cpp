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

using desktop::compositor::Pacing;

int failures = 0;

void check(const char *what, bool held) {
  if (!held) {
    printf("%s\n", what);
    ++failures;
  }
}

void drawMany(Pacing &pacing, uint64_t cost, uint32_t passes) {
  for (uint32_t pass = 0; pass < passes; ++pass) {
    pacing.drew(cost);
  }
}
} // namespace

int main() {
  constexpr uint64_t kShown = 1'000'000;
  constexpr uint64_t kRefresh = kShown + Pacing::kPeriod;
  constexpr uint64_t kDeadline = kRefresh - Pacing::kInitialMargin;

  {
    Pacing pacing;
    auto plan = pacing.plan(5000);
    check("with nothing shown a pass starts at once", plan.start == 5000);
    check("with nothing shown a pass aims at nothing", plan.refresh == 0);
    check("with nothing shown there is no deadline", pacing.deadline(5000) == 0);
  }

  {
    Pacing pacing;
    pacing.shown(kShown);
    check("damage as a present is shown waits for the next refresh's deadline",
          pacing.plan(kShown).start == kDeadline);
    check("a pass aims at the refresh its margin is before",
          pacing.plan(kShown).refresh == kRefresh);
    check("damage just before the deadline waits for it",
          pacing.plan(kDeadline - 1).start == kDeadline);
    check("damage at the deadline starts at once", pacing.plan(kDeadline).start == kDeadline);
    check("damage after the deadline waits for the refresh after",
          pacing.plan(kDeadline + 1).start == kDeadline + Pacing::kPeriod);
    check("refreshes are predicted past ones with nothing shown",
          pacing.plan(kShown + 5 * Pacing::kPeriod).refresh == kShown + 6 * Pacing::kPeriod);
    check("an old present predicts nothing",
          pacing.plan(kShown + Pacing::kTrusted + 1).start == kShown + Pacing::kTrusted + 1);
    check("a clock before the present predicts nothing",
          pacing.plan(kShown - 1).start == kShown - 1);
    check("the deadline is when a pass would start", pacing.deadline(kShown) == kDeadline);

    pacing.clear();
    check("clearing forgets the present", pacing.plan(kShown).start == kShown);
  }

  {
    // A later report is the waiting thread's latency, so it does not move the refreshes.
    Pacing pacing;
    pacing.shown(kShown);
    pacing.shown(kRefresh + Pacing::kLatency);
    check("a late report does not move the prediction",
          pacing.plan(kRefresh + Pacing::kLatency).refresh == kRefresh + Pacing::kPeriod);

    // An earlier one means the refreshes are earlier than predicted.
    pacing.shown(kRefresh + Pacing::kPeriod - 100);
    check("an early report does",
          pacing.plan(kRefresh + Pacing::kPeriod).refresh == kRefresh + 2 * Pacing::kPeriod - 100);

    // One later than any latency is a display that moved.
    Pacing moved;
    moved.shown(kShown);
    moved.shown(kRefresh + Pacing::kLatency + 1);
    check("a report far from the prediction starts it again",
          moved.plan(kRefresh + Pacing::kLatency + 1).refresh ==
              kRefresh + Pacing::kLatency + 1 + Pacing::kPeriod);

    // A pass that missed refreshes is still counted to the nearest one.
    Pacing skipped;
    skipped.shown(kShown);
    skipped.shown(kShown + 3 * Pacing::kPeriod + 200);
    check("a report some refreshes on is latency from the nearest one",
          skipped.plan(kShown + 3 * Pacing::kPeriod + 200).refresh == kShown + 4 * Pacing::kPeriod);
  }

  {
    Pacing pacing;
    check("the margin starts at its initial value", pacing.margin() == Pacing::kInitialMargin);

    pacing.drew(Pacing::kInitialMargin + 1000);
    check("a costlier pass raises the margin at once",
          pacing.margin() == Pacing::kInitialMargin + 1000 + Pacing::kGuard);
  }

  {
    // Cheap passes bring the margin down, but only a step a settling period.
    Pacing pacing;
    drawMany(pacing, 1000, Pacing::kSettle - 1);
    check("the margin does not fall until cheap passes have settled",
          pacing.margin() == Pacing::kInitialMargin);

    drawMany(pacing, 1000, 1);
    check("it falls a step once they have",
          pacing.margin() < Pacing::kInitialMargin &&
              pacing.margin() >= Pacing::kInitialMargin - Pacing::kStep);

    drawMany(pacing, 1000, Pacing::kSettle * 40);
    check("it comes to rest at the guard above the cost",
          pacing.margin() >= 1000 + Pacing::kGuard &&
              pacing.margin() < 1000 + Pacing::kGuard + Pacing::kBand + Pacing::kStep);

    // Hysteresis: a prediction just below the margin leaves it.
    auto settled = pacing.margin();
    drawMany(pacing, settled - Pacing::kGuard - Pacing::kBand + 1, Pacing::kSettle * 4);
    check("a prediction inside the band leaves the margin alone", pacing.margin() == settled);

    // One expensive pass comes back at once, and stays for the window's length.
    pacing.drew(5000);
    auto raised = pacing.margin();
    check("one costly pass raises it", raised == 5000 + Pacing::kGuard);
    drawMany(pacing, 500, Pacing::kWindow - 1);
    check("and it stays while that pass is in the window", pacing.margin() == raised);
  }

  {
    Pacing pacing;
    drawMany(pacing, 1000, Pacing::kSettle * 40);
    auto margin = pacing.margin();
    check("a pass that lands is not a miss", !pacing.landed(kRefresh, kRefresh + 300));
    check("a pass aimed at nothing cannot miss", !pacing.landed(0, kRefresh * 2));
    check("nor does landing change the margin", pacing.margin() == margin);

    check("a pass a refresh late is a miss", pacing.landed(kRefresh, kRefresh + Pacing::kPeriod));
    check("a miss raises the margin", pacing.margin() == margin + Pacing::kMissPenalty);

    // Cheap passes do not bring it down until the hold is over.
    drawMany(pacing, 1000, Pacing::kMissHold);
    check("a miss holds the margin up", pacing.margin() == margin + Pacing::kMissPenalty);
    drawMany(pacing, 1000, Pacing::kSettle);
    check("and it falls once the hold is over", pacing.margin() < margin + Pacing::kMissPenalty);
  }

  {
    Pacing pacing;
    drawMany(pacing, 100'000, 1);
    check("the margin never reaches the whole period", pacing.margin() == Pacing().maximumMargin());
    for (auto miss = 0; miss < 20; ++miss) {
      pacing.landed(kRefresh, kRefresh + Pacing::kPeriod);
    }
    check("nor do misses take it past the maximum", pacing.margin() == Pacing().maximumMargin());

    Pacing cheap;
    drawMany(cheap, 0, Pacing::kSettle * 80);
    check("the margin stops at its minimum", cheap.margin() >= Pacing::kMinimumMargin);
    check("and reaches it", cheap.margin() < Pacing::kMinimumMargin + Pacing::kBand);
  }

  // An output that reports 120 Hz is paced at its period, and one with variable refresh not at all.
  {
    Pacing pacing;
    pacing.setRefresh(120'000, false);
    constexpr uint64_t kPeriod120 = 8'333;
    check("120 Hz's period", pacing.period() == kPeriod120);
    check("120 Hz's largest margin", pacing.maximumMargin() == kPeriod120 - 1'000);
    pacing.shown(kShown);
    check("a pass aims at the next 120 Hz refresh",
          pacing.plan(kShown + 1).refresh == kShown + kPeriod120);
    check("a present a 120 Hz refresh late is a miss",
          pacing.landed(kShown + kPeriod120, kShown + 2 * kPeriod120));

    Pacing variable;
    variable.setRefresh(120'000, true);
    variable.shown(kShown);
    auto plan = variable.plan(kShown + 1);
    check("variable refresh starts a pass at once", (plan.start == kShown + 1) && !plan.refresh);
    check("and gives no deadline", variable.deadline(kShown + 1) == 0);
    variable.setRefresh(0, false);
    check("no refresh rate is 60 Hz's period", variable.period() == Pacing::kPeriod);
  }

  if (failures) {
    printf("%d pacing checks failed\n", failures);
    return 1;
  }
  printf("pacing checks passed\n");
  return 0;
}

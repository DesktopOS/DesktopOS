/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   GPU pass pacing tests
 *   Desktop Core Program
 **********************************************************/
#include "pacing.h"

#include <math.h>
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

// How a display shows a frame: at the next of refreshes a period apart; as soon as it is ready; or,
// as a Mac's panel, at a 240th of a second at least two after the one before, which it has to be
// ready two milliseconds before.
enum class Display { kFixed, kVariable, kMac };

constexpr double kPanelStep = 1e6 / 240;

double shownAt(Display display, double ready, double before, double period) {
  switch (display) {
  case Display::kFixed:
    return ceil(ready / period) * period;
  case Display::kVariable:
    return fmax(ready + 300, before + period);
  case Display::kMac:
    break;
  }
  return fmax(ceil((ready + 2000) / kPanelStep) * kPanelStep, before + 2 * kPanelStep);
}

// Shows a client's frames that each ask to be `asked` after the one before, on a display that is a
// little slower than it says, with timers and reports that come up to a fifth of a millisecond
// late. Returns how many of the last 1000 were further than 0.3 ms from that.
int framesAstray(Display display, uint32_t millihertz, uint64_t asked) {
  constexpr int kFrames = 1100, kCounted = 1000;
  constexpr double kPassCost = 1500;
  auto period = 1e9 / millihertz * 1.00003;

  Pacing pacing;
  pacing.setRefresh(millihertz, display != Display::kFixed);
  auto before = 60 * period, now = before + 100;
  pacing.shown(static_cast<uint64_t>(now));
  auto astray = 0;
  for (auto frame = 0; frame < kFrames; ++frame) {
    auto late = [&](int of) { return 20.0 + (frame * of) % 180; };
    auto due = pacing.release(pacing.refresh() + asked, false, static_cast<uint64_t>(now));
    now = static_cast<double>(due) + late(37);
    auto plan = pacing.plan(static_cast<uint64_t>(now));
    if (static_cast<double>(plan.start) > now) {
      now = static_cast<double>(plan.start) + late(53);
    }
    auto shown = shownAt(display, now + kPassCost + late(71), before, period);
    now = shown + late(91);
    pacing.shown(static_cast<uint64_t>(now), due);
    pacing.drew(static_cast<uint64_t>(kPassCost));
    if (frame >= kFrames - kCounted) {
      astray += fabs(shown - before - static_cast<double>(asked)) > 300;
    }
    before = shown;
  }
  return astray;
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

  // A commit asking for a time enters the scene for the pass that aims at the refresh it wants.
  {
    constexpr uint64_t kPeriod = Pacing::kPeriod;
    Pacing unknown;
    check("with nothing shown a commit enters at its target",
          unknown.release(kShown + 50'000, false, kShown) == kShown + 50'000);
    check("or half a period before it for the nearest refresh",
          unknown.release(kShown + 50'000, true, kShown) == kShown + 50'000 - kPeriod / 2);
    check("and never before now", unknown.release(kShown, false, kShown + 10) == kShown + 10);

    Pacing pacing;
    pacing.shown(kShown);
    auto margin = pacing.margin();
    auto wanted = kShown + 3 * kPeriod;
    auto at = pacing.release(kShown + 2 * kPeriod + kPeriod / 3, false, kShown + 1);
    check("a commit enters half a period before the pass for the first refresh after its target",
          at == wanted - margin - kPeriod / 2);
    check("which aims at that refresh", pacing.plan(at).refresh == wanted);
    check("after the pass for the refresh before it has started", wanted - kPeriod - margin < at);
    check("a commit for a refresh exactly enters for that refresh",
          pacing.plan(pacing.release(wanted, false, kShown + 1)).refresh == wanted);
    check(
        "the nearest refresh may be the one before the target",
        pacing.plan(pacing.release(kShown + 2 * kPeriod + kPeriod / 3, true, kShown + 1)).refresh ==
            kShown + 2 * kPeriod);
    check("or the one after it",
          pacing.plan(pacing.release(kShown + 2 * kPeriod + 2 * kPeriod / 3, true, kShown + 1))
                  .refresh == wanted);
    check("a target as far past a refresh as a report of it can be is for that refresh",
          pacing.plan(pacing.release(wanted + Pacing::kLatency, false, kShown + 1)).refresh ==
              wanted);
    check("and one further past it for the next",
          pacing.plan(pacing.release(wanted + Pacing::kLatency + 1, false, kShown + 1)).refresh ==
              wanted + kPeriod);
    check("a target already shown enters at once",
          pacing.release(kShown - 1, false, kShown + 5) == kShown + 5);
    check("one too near to wait for enters at once",
          pacing.release(kShown + kPeriod, false, kShown + kPeriod - 100) ==
              kShown + kPeriod - 100);

    Pacing variable;
    variable.setRefresh(120'000, true);
    variable.shown(kShown);
    check("with variable refresh and no pass measured a commit enters at its target",
          variable.release(kShown + 20'000, true, kShown) == kShown + 20'000);
    variable.shown(kShown + 8'400, kShown + 1'000);
    check("a present that the display may have held back measures none", variable.lag() == 0);
    variable.shown(kShown + 30'000, kShown + 8'000);
    check("nor does one due before the one before it was shown", variable.lag() == 0);
    variable.shown(kShown + 50'000, kShown + 45'000);
    check("any other measures how long a pass takes to the screen", variable.lag() == 5'000);
    check("which is how long before its target a commit then enters",
          variable.release(kShown + 70'000, false, kShown + 50'000) == kShown + 65'000);
    variable.shown(kShown + 70'000, kShown + 64'200);
    check("a longer one counts in part", variable.lag() == 5'100);
    variable.shown(kShown + 78'400, kShown + 74'100);
    check("and a shorter one though it came as soon as it could", variable.lag() == 5'000);
    check("the time shown is the report's", variable.refresh() == kShown + 78'400);
  }

  // Frames that ask to be a time apart are shown that far apart.
  check("two refreshes of 60 Hz", framesAstray(Display::kFixed, 60'000, 33'334) == 0);
  check("two refreshes of 120 Hz", framesAstray(Display::kFixed, 120'000, 16'667) == 0);
  check("ten refreshes of 240 Hz", framesAstray(Display::kFixed, 240'000, 41'667) == 0);
  check("with variable refresh, 16.7 ms", framesAstray(Display::kVariable, 120'000, 16'667) == 0);
  check("with variable refresh, 11 ms", framesAstray(Display::kVariable, 120'000, 11'000) == 0);
  // A panel that takes frames at fixed times gets one late each time the average nears an edge.
  check("on a Mac's panel, 16.7 ms", framesAstray(Display::kMac, 120'000, 16'667) <= 5);
  check("on a Mac's panel, 41.7 ms", framesAstray(Display::kMac, 120'000, 41'667) <= 5);

  if (failures) {
    printf("%d pacing checks failed\n", failures);
    return 1;
  }
  printf("pacing checks passed\n");
  return 0;
}

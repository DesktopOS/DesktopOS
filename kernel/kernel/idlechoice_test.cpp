/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Idle state choice test
 *   Desktop Kernel Core Component
 **********************************************************/
// kernel/include/kernel/idlechoice.h on the build machine, with the states the XPS 13's _CST gives
// every processor: MWAIT 0x0 with an exit latency of 1 us, 0x21 with 127 us and 0x60 with 1048 us.
#include <kernel/idlechoice.h>

#include <cstdio>

namespace desktop::kernel::idle {
namespace {

constexpr IdleState kXps13[] = {
    {.entry = IdleEntry::kMwait, .address = 0x00, .exitLatency = 1},
    {.entry = IdleEntry::kMwait, .address = 0x21, .exitLatency = 127},
    {.entry = IdleEntry::kMwait, .address = 0x60, .exitLatency = 1048},
};
constexpr unsigned kCount = 3;

int failures = 0;

void check(const char *what, bool passed) {
  if (!passed) {
    std::printf("FAILED: %s\n", what);
    ++failures;
  }
}

Choice choose(uint64_t available, const History &history) {
  return idle::choose(kXps13, kCount, available, history);
}

// What Linux's intel_idle reported for the same table.
void residencies() {
  check("0x21's residency", residency(kXps13[1]) == 381);
  check("0x60's residency", residency(kXps13[2]) == 3144);
}

// With nothing recent to go by, the next timer decides.
void timer() {
  History history;
  auto none = choose(kNoTimer, history);
  check("no timer: the deepest", (none.state == 2) && !none.promoteAfter);
  check("a timer 2 ms away: 0x21", choose(2000, history).state == 1);
  check("a timer 3144 us away: 0x60", choose(3144, history).state == 2);
  check("a timer 300 us away: the first", choose(300, history).state == 0);
  check("a single state", idle::choose(kXps13, 1, kNoTimer, history).state == 0);
}

// A touchpad reporting every 7 ms with a finger resting on it, as the XPS 13's did: each report
// starts an I2C read that ends about 1.2 ms later, and the next report comes about 5.3 ms after
// that. Every period is long enough for 0x21 and half of them for 0x60, so the processor stays in
// 0x21 throughout, and the promotion wake it asks for is later than the next report.
void touchpad() {
  History history;
  for (unsigned period = 0; period < 32; ++period) {
    history.record((period % 2) ? 5300 : 1200);
    auto choice = choose(kNoTimer, history);
    if (period >= 7) {
      check("a resting finger: 0x21", choice.state == 1);
      check("a resting finger: no wake before the next report", choice.promoteAfter > 5300);
    }
  }
}

// The reports with a period cut short by a promotion wake where the timer leaves less time: still
// 0x21, since the wake's long period is one in three.
void promotedTouchpad() {
  History history;
  for (unsigned frame = 0; frame < 8; ++frame) {
    history.record(1200);
    history.record(4000);
    history.record(1300);
  }
  check("a resting finger with promotions: 0x21", choose(kNoTimer, history).state == 1);
}

// A burst of short periods, as kernel-address TLB invalidations made on the HP EliteBook 745 G6,
// then a quiet stretch: the first state, with wakes that each record a long period, until five of
// the last eight are long enough for the deepest.
void burst() {
  History history;
  for (unsigned period = 0; period < 8; ++period) {
    history.record(30);
  }
  unsigned wakes = 0;
  for (;;) {
    auto choice = choose(kNoTimer, history);
    if (choice.state == 2) {
      break;
    }
    check("after a burst: the first state", choice.state == 0);
    check("after a burst: a wake twice the deepest's residency away",
          choice.promoteAfter == 2 * 3144);
    if (!choice.promoteAfter || (++wakes > 8)) {
      check("after a burst: promotion ends", false);
      return;
    }
    history.record(choice.promoteAfter);
  }
  check("after a burst: five wakes", wakes == 5);
}

// No promotion wake when the timer would end the period sooner.
void nearTimer() {
  History history;
  for (unsigned period = 0; period < 8; ++period) {
    history.record(30);
  }
  auto choice = choose(5000, history);
  check("a near timer: the first state", choice.state == 0);
  check("a near timer: no wake", !choice.promoteAfter);
}

// Fewer than half short is enough: three of eight still allow a state, four do not.
void limit() {
  History history;
  for (unsigned period = 0; period < 8; ++period) {
    history.record((period < 5) ? 10000 : 1000);
  }
  check("three short of eight: 0x60", choose(kNoTimer, history).state == 2);
  history.record(1000);
  check("four short of eight: 0x21", choose(kNoTimer, history).state == 1);
}

// A halt is not measured and counts as long.
void unmeasured() {
  History history;
  for (unsigned period = 0; period < 8; ++period) {
    history.record(30);
  }
  for (unsigned period = 0; period < 5; ++period) {
    history.record(History::kUnmeasured);
  }
  check("five halts: the deepest", choose(kNoTimer, history).state == 2);
  history.clear();
  check("a cleared history: the deepest", choose(kNoTimer, history).state == 2);
}
} // namespace
} // namespace desktop::kernel::idle

int main() {
  using namespace desktop::kernel::idle;
  residencies();
  timer();
  touchpad();
  promotedTouchpad();
  burst();
  nearTimer();
  limit();
  unmeasured();
  if (failures) {
    std::printf("%d failed\n", failures);
    return 1;
  }
  return 0;
}

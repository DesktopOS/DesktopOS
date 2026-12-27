/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Tests of when composition goes back to the GPU
 *   Desktop Core Program
 **********************************************************/
#include "recovery.h"

#include <stdio.h>

namespace {

using desktop::compositor::Recovery;

int failures = 0;

void check(const char *what, bool held) {
  if (!held) {
    printf("%s\n", what);
    ++failures;
  }
}
} // namespace

int main() {
  constexpr uint64_t kStart = 100'000'000;

  {
    Recovery recovery;
    check("nothing is due before a fallback", !recovery.due());
    check("a first fallback is tried", recovery.fellBack(kStart));
    check("the first attempt waits for the driver's reset",
          recovery.due() == kStart + Recovery::kDelays[0]);
    check("the GPU is not failing before that attempt", !recovery.failing());

    auto now = kStart + Recovery::kDelays[0];
    for (size_t attempt = 1; attempt < Recovery::kDelays.size(); ++attempt) {
      check("a failed attempt before the last is followed by another", recovery.failed(now));
      check("each attempt backs off", recovery.due() == now + Recovery::kDelays[attempt]);
      check("the GPU is failing once an attempt failed", recovery.failing());
      now += Recovery::kDelays[attempt];
    }
    check("the last failed attempt gives up", !recovery.failed(now));
    check("nothing is due once given up", !recovery.due());
    check("given up stays given up", recovery.abandoned() && recovery.failing());
    check("a later fallback is not tried", !recovery.fellBack(now + Recovery::kTrial * 10));
  }

  {
    Recovery recovery;
    recovery.fellBack(kStart);
    auto back = kStart + Recovery::kDelays[0];
    recovery.failed(back);
    recovery.returned(back);
    check("nothing is due once back", !recovery.due() && !recovery.failing());
    check("a fallback long after returning is tried",
          recovery.fellBack(back + Recovery::kTrial + 1));
    check("which starts the attempts over",
          recovery.due() == back + Recovery::kTrial + 1 + Recovery::kDelays[0]);
  }

  {
    Recovery recovery;
    recovery.fellBack(kStart);
    auto now = kStart + Recovery::kDelays[0];
    for (size_t attempt = 1; attempt < Recovery::kDelays.size(); ++attempt) {
      recovery.returned(now);
      now += Recovery::kTrial - 1;
      check("a fallback soon after returning is tried", recovery.fellBack(now));
      check("after the delay following the one that brought it back",
            recovery.due() == now + Recovery::kDelays[attempt]);
      now += Recovery::kDelays[attempt];
    }
    recovery.returned(now);
    check("a fallback soon after the last delay's return gives up",
          !recovery.fellBack(now + Recovery::kTrial - 1));
    check("and nothing is due", !recovery.due());
    check("given up stays given up", recovery.abandoned());
  }

  {
    Recovery recovery;
    recovery.fellBack(kStart);
    recovery.failed(kStart + Recovery::kDelays[0]);
    auto back = kStart + Recovery::kDelays[0] + Recovery::kDelays[1];
    recovery.returned(back);
    recovery.fellBack(back + 1);
    check("a failed attempt counts toward backing off after a return",
          recovery.due() == back + 1 + Recovery::kDelays[2]);
  }

  {
    Recovery recovery;
    recovery.fellBack(kStart);
    recovery.failed(kStart + Recovery::kDelays[0]);
    recovery.returned(kStart + Recovery::kDelays[0] + Recovery::kDelays[1]);
    auto later = kStart + 10 * Recovery::kTrial;
    recovery.fellBack(later);
    check("attempts count again from the first after a return",
          recovery.due() == later + Recovery::kDelays[0]);
  }

  {
    Recovery recovery;
    recovery.fellBack(kStart);
    auto now = kStart + Recovery::kDelays[0];
    recovery.postpone(now);
    check("a postponed attempt comes shortly after", recovery.due() == now + Recovery::kPostponed);
    now += Recovery::kPostponed;
    check("a postponed attempt is not counted", recovery.failed(now));
    check("so the next delay is the second", recovery.due() == now + Recovery::kDelays[1]);
    Recovery idle;
    idle.postpone(now);
    check("postponing with nothing due makes nothing due", !idle.due());
  }

  if (failures == 0) {
    printf("GPU recovery: all checks passed\n");
  }
  return failures ? 1 : 0;
}

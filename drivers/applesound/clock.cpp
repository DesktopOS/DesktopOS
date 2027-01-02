/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The clocks of a Mac's sound ports
 *   Desktop Drivers
 **********************************************************/
/*
 * Adapted from OpenBSD's sys/arch/arm64/dev/aplnco.c.
 *
 * Copyright (c) 2022 Mark Kettenis <kettenis@openbsd.org>
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */
#include "clock.h"

namespace desktop::apple_sound {
namespace {
constexpr size_t kControl = 0x0;
constexpr uint32_t kRun = 1u << 31;
constexpr size_t kDivider = 0x4;
constexpr size_t kShortfall = 0x8;
constexpr size_t kExcess = 0xc;

// The divider counts quarters of itself with a shift register of eleven bits that feeds back on
// itself, so what it is given is the state that register is in that many steps before its end.
constexpr uint32_t kStates = 0x7ff;
constexpr uint32_t kFeedback = 0xa01;

// The steps the divider takes beyond those it counts.
constexpr uint64_t kUncounted = 2;

uint32_t stateAt(uint64_t count) {
  uint32_t state = kStates;
  for (uint64_t left = kStates; left; --left) {
    state = (state & 1) ? (state >> 1) ^ (kFeedback >> 1) : state >> 1;
    if (left == count) {
      return state;
    }
  }
  return 0;
}
} // namespace

std::optional<Division> divide(uint64_t clock, uint32_t wanted) {
  if (!wanted) {
    return std::nullopt;
  }
  auto halves = clock * 2 / wanted;
  auto quarter = halves / 4;
  if ((quarter < kUncounted) || (quarter - kUncounted > kStates)) {
    return std::nullopt;
  }
  auto shortfall = static_cast<uint32_t>(clock * 2 - halves * wanted);
  return Division{(stateAt(quarter - kUncounted) << 2) | static_cast<uint32_t>(halves & 3),
                  shortfall, shortfall - wanted};
}

void startClock(drivers::RegisterBlock &registers, unsigned index, const Division &division) {
  auto at = index * kClockStride;
  registers.change(at + kControl, kRun, 0);
  registers.write(at + kDivider, division.divider);
  registers.write(at + kShortfall, division.shortfall);
  registers.write(at + kExcess, division.excess);
  registers.change(at + kControl, kRun, kRun);
}

void stopClock(drivers::RegisterBlock &registers, unsigned index) {
  registers.change(index * kClockStride + kControl, kRun, 0);
}
} // namespace desktop::apple_sound

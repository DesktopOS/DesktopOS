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
#pragma once
#include "../registers/block.h"

#include <cstddef>
#include <cstdint>
#include <optional>

// The oscillators a Mac's sound ports run on (`apple,nco`), one for each, whose frequency is set to
// a fraction of a fixed clock's. See drivers/audio.md#a-macs-sound.
namespace desktop::apple_sound {
constexpr size_t kClockStride = 0x4000;

// What an oscillator divides its clock by: a whole number of halves, and how far short of the
// frequency that is, which it makes up by taking one half more now and then.
struct Division {
  uint32_t divider = 0;
  uint32_t shortfall = 0;
  uint32_t excess = 0;
  bool operator==(const Division &) const = default;
};

// That for `wanted` Hz from `clock` Hz, or nothing for one out of reach.
std::optional<Division> divide(uint64_t clock, uint32_t wanted);

// Runs oscillator `index` as `division` says, and stops it.
void startClock(drivers::RegisterBlock &registers, unsigned index, const Division &division);
void stopClock(drivers::RegisterBlock &registers, unsigned index);
} // namespace desktop::apple_sound

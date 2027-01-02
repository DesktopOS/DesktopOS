/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The sound ports of a Mac
 *   Desktop Drivers
 **********************************************************/
/*
 * Adapted from OpenBSD's sys/arch/arm64/dev/aplmca.c.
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
#include <functional>

// One of the ports a Mac sends sound to its codec and its speakers' amplifiers through, and takes
// it from both (`apple,mca`): I2S with a slot for each channel, which the port clocks. See
// drivers/audio.md#a-macs-sound.
namespace desktop::apple_sound {
// What the registers of a port take, and of what connects the DMA controller to it.
constexpr size_t kPortStride = 0x4000;
constexpr size_t kAdapterStride = 0x8000;

enum class Direction { kPlay, kRecord };

// The slots of a frame in one direction: how many, how many bits each has, and how many carry
// something, from the first on. A slot has 16 bits or 32.
struct Slots {
  uint32_t count;
  uint32_t bits;
  uint32_t used;
};

// What goes by on the pins of one port or more, a bit for each in `pins`. A port's oscillator runs
// at `frameBits` for each frame.
struct Wire {
  uint32_t frameBits;
  Slots play;
  Slots record;
  uint32_t pins;
};

// One port's clocks and the units that turn words into bits and back, which use the pins of the
// ports `wire` says.
class Port {
public:
  // `wait` stands still for so many microseconds.
  Port(drivers::RegisterBlock &ports, drivers::RegisterBlock &adapters, unsigned number,
       const Wire &wire, std::function<void(uint32_t microseconds)> wait)
      : ports_(ports), adapters_(adapters), number_(number), wire_(wire), wait_(std::move(wait)) {}

  // The DMA controller's channel for each direction. One that records has another than the first it
  // could, whose data would come back as what is played.
  unsigned channel(Direction direction) const {
    return number_ * 4 + ((direction == Direction::kPlay) ? 0 : 3);
  }

  // Turns everything of the port's off, whatever it was left doing.
  void quiet();

  // Sends the bit and frame clocks out, and stops them. The oscillator has to be running.
  void startClocks();
  void stopClocks();

  // Readies a direction, before its DMA channel starts, and lets its samples through, after.
  void prepare(Direction direction);
  void start(Direction direction);
  void stop(Direction direction);

private:
  struct Way;
  static const Way &wayOf(Direction direction);
  size_t at(size_t offset) const { return number_ * kPortStride + offset; }
  void follow(const Way &way, uint32_t clock);

  // Changes a register of each port whose pins are used.
  void changePins(size_t offset, uint32_t mask, uint32_t value);

  drivers::RegisterBlock &ports_;
  drivers::RegisterBlock &adapters_;
  unsigned number_;
  Wire wire_;
  std::function<void(uint32_t microseconds)> wait_;
};
} // namespace desktop::apple_sound

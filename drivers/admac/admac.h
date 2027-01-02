/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The DMA controllers of a Mac's sound
 *   Desktop Drivers
 **********************************************************/
/*
 * Adapted from OpenBSD's sys/arch/arm64/dev/apldma.c.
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
#include <span>

// The controllers that move samples of 32 or 16 bits between memory and a Mac's sound ports or its
// microphones (`apple,admac`). See drivers/audio.md#a-macs-sound.
namespace desktop::admac {
// The registers a controller has.
constexpr size_t kRegistersSize = 0x34000;

// The most pieces of memory a channel holds at once, beyond the one it is at.
constexpr uint32_t kMostQueued = 4;

// Which of the controller's four interrupts is connected, as its node's `interrupts-extended` says:
// the first, whose entry names a controller where those before it are a zero each.
std::optional<unsigned> connectedOutput(std::span<const uint32_t> interrupts);

// How many of a frame's samples move together, and how wide each is.
enum class Frame : uint32_t { kTwo = 1, kFour = 2 };
enum class Word : uint32_t { k16 = 1, k32 = 2 };

// How many channels may be in use at once that go to memory, each of which needs a place of its own
// in the controller's.
unsigned placesToMemory(drivers::RegisterBlock &registers);

// One channel: an even one takes samples from memory, and an odd one to it. It goes through the
// pieces of memory it was given in turn, and stands still while it has none.
class Channel {
public:
  // `output` is which of the controller's four interrupts is connected. Channels that go the same
  // way and may be in use at once each need another `place`.
  Channel(drivers::RegisterBlock &registers, unsigned number, unsigned output, unsigned place = 0)
      : registers_(registers), number_(number), output_(output), place_(place) {}

  // Empties the channel and readies it, with nothing moving.
  void prepare(Frame frame, Word word = Word::k32);

  // Gives it a piece of memory by its device address, whole frames. False if it has as many as it
  // holds.
  bool give(uint64_t address, uint32_t bytes);

  void start();

  // What it holds is kept until it is readied again.
  void stop();

  // What came of the pieces since the last look, in the order they were given: how many are done
  // with, and whether any went wrong. Takes the interrupt down.
  struct Progress {
    uint32_t done = 0;
    bool failed = false;
  };
  Progress look();

private:
  size_t at(size_t offset) const { return 0x8000 + number_ * 0x200 + offset; }
  size_t descriptors() const { return 0x10000 + (number_ / 2) * 4 + (number_ & 1) * 0x4000; }
  size_t reports() const { return descriptors() + 0x100; }
  bool toMemory() const { return number_ & 1; }

  drivers::RegisterBlock &registers_;
  unsigned number_;
  unsigned output_;
  unsigned place_;
};
} // namespace desktop::admac

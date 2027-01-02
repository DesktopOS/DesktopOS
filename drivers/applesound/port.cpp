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
#include "port.h"

#include <algorithm>

namespace desktop::apple_sound {
namespace {
// The clock a port takes from its oscillator, and the frame clock it makes of that.
constexpr size_t kStatus = 0x000;
constexpr uint32_t kStatusOn = 1u << 0;
constexpr size_t kClockDivider = 0x004;
constexpr uint32_t kUndivided = 1u << 8;
constexpr size_t kFrameStatus = 0x100;
constexpr size_t kFrameClock = 0x104;
constexpr size_t kFrameHigh = 0x108;
constexpr size_t kFrameLow = 0x10c;

// What its pins carry.
constexpr size_t kPins = 0x600;
constexpr uint32_t kPinsClocks = 3u << 1;
constexpr uint32_t kPinsData = 1u << 3;
constexpr size_t kPinsClock = 0x604;
constexpr unsigned kPinsClockShift = 8;
constexpr size_t kPinsSource = 0x608;

// Each of the units that turn words into bits or back. Its shape says how many slots a frame has,
// their width and on which edge a bit changes, which for what the codec and the amplifiers take is
// what a clear bit says, and which port's frames it follows.
constexpr size_t kUnitStatus = 0x0;
constexpr uint32_t kUnitOn = 1u << 0;
constexpr uint32_t kUnitReset = 1u << 1;
constexpr uint32_t kShapeWidth16 = 0x04u << 4;
constexpr uint32_t kShapeWidth32 = 0x10u << 4;
constexpr unsigned kShapeFollowShift = 16;
constexpr uint32_t kShapeFollow = 7u << kShapeFollowShift;
constexpr uint32_t kFollowNone = 0;
constexpr uint32_t kFollowReset = 7;

// A bit for each slot that is left out.
constexpr uint32_t kEverySlot = 0xffffffff;
constexpr uint32_t allBut(uint32_t slots) { return ~((1u << slots) - 1); }

// I2S has a frame's first bit one clock after the frame does.
constexpr uint32_t kFirstBit = 1;

// What the DMA controller is told of a stream: how many words move together, of which there are at
// most four, and how many bits short of 32 each is.
constexpr uint32_t adapterFor(const Slots &slots) {
  auto missing = 32 - slots.bits;
  return (std::min(slots.used, 4u) << 20) | (2u << 13) | (missing << 8) | (2u << 5) | missing;
}

constexpr uint32_t kResetTime = 50;
constexpr uint32_t kSettleTime = 100;
} // namespace

struct Port::Way {
  size_t unit;
  size_t shape;
  uint32_t shapeFixed;
  size_t firstBit;
  size_t slots;
  size_t adapter;
};

const Port::Way &Port::wayOf(Direction direction) {
  static constexpr Way kPlay{0x300, 0x4, 7u << 12, 0x8, 0xc, 0x0000};
  static constexpr Way kRecord{0x400, 0x8, (3u << 12) | (1u << 15), 0xc, 0x10, 0x4000};
  return (direction == Direction::kPlay) ? kPlay : kRecord;
}

void Port::changePins(size_t offset, uint32_t mask, uint32_t value) {
  for (unsigned port = 0; wire_.pins >> port; ++port) {
    if (wire_.pins & (1u << port)) {
      ports_.change(port * kPortStride + offset, mask, value);
    }
  }
}

void Port::follow(const Way &way, uint32_t clock) {
  ports_.change(at(way.unit + way.shape), kShapeFollow, clock << kShapeFollowShift);
}

void Port::quiet() {
  for (auto direction : {Direction::kPlay, Direction::kRecord}) {
    stop(direction);
  }
  stopClocks();
}

void Port::startClocks() {
  ports_.write(at(kFrameHigh), wire_.frameBits / 2 - 1);
  ports_.write(at(kFrameLow), wire_.frameBits / 2 - 1);
  ports_.write(at(kClockDivider), kUndivided);
  changePins(kPinsClock, ~0u, (number_ + 1) << kPinsClockShift);
  changePins(kPins, kPinsClocks, kPinsClocks);
  ports_.write(at(kFrameClock), number_ + 1);
  ports_.change(at(kFrameStatus), kStatusOn, kStatusOn);
  ports_.change(at(kStatus), kStatusOn, kStatusOn);
}

void Port::stopClocks() {
  ports_.change(at(kFrameStatus), kStatusOn, 0);
  ports_.change(at(kStatus), kStatusOn, 0);
  changePins(kPins, kPinsClocks, 0);
  changePins(kPinsClock, ~0u, 0);
}

void Port::prepare(Direction direction) {
  const auto &way = wayOf(direction);
  auto playing = direction == Direction::kPlay;
  const auto &slots = playing ? wire_.play : wire_.record;
  ports_.write(at(way.unit + way.shape), (slots.count - 1) |
                                             ((slots.bits == 16) ? kShapeWidth16 : kShapeWidth32) |
                                             way.shapeFixed | ((number_ + 1) << kShapeFollowShift));
  ports_.write(at(way.unit + way.firstBit), kFirstBit);
  ports_.write(at(way.unit + way.slots), kEverySlot);
  ports_.write(at(way.unit + way.slots + 4), allBut(slots.used));
  if (playing) {
    ports_.write(at(way.unit + way.slots + 8), kEverySlot);
    ports_.write(at(way.unit + way.slots + 12), allBut(slots.count));
    changePins(kPinsSource, ~0u, 1u << (number_ * 2));
    changePins(kPins, kPinsData, kPinsData);
  } else {
    // Which ports' pins it takes the data from, which are one where either is.
    ports_.write(at(way.unit + 4), wire_.pins);
  }
  adapters_.write(number_ * kAdapterStride + way.adapter, adapterFor(slots));

  // The unit is reset while it follows no port's frames, and then follows this one's.
  follow(way, kFollowNone);
  follow(way, kFollowReset);
  ports_.change(at(way.unit + kUnitStatus), kUnitOn | kUnitReset, kUnitReset);
  wait_(kResetTime);
  follow(way, kFollowNone);
  follow(way, number_ + 1);
  wait_(kSettleTime);
}

void Port::start(Direction direction) {
  ports_.change(at(wayOf(direction).unit + kUnitStatus), kUnitOn | kUnitReset, kUnitOn);
}

void Port::stop(Direction direction) {
  ports_.change(at(wayOf(direction).unit + kUnitStatus), kUnitOn, 0);
  if (direction == Direction::kPlay) {
    changePins(kPins, kPinsData, 0);
    changePins(kPinsSource, ~0u, 0);
  }
}
} // namespace desktop::apple_sound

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
// their width and on which edge a bit changes, which for what the codec takes is that a clear bit
// says, and which port's frames it follows.
constexpr size_t kUnitStatus = 0x0;
constexpr uint32_t kUnitOn = 1u << 0;
constexpr uint32_t kUnitReset = 1u << 1;
constexpr uint32_t kShapeTwoSlots = 1;
constexpr uint32_t kShapeWidth32 = 0x10u << 4;
constexpr unsigned kShapeFollowShift = 16;
constexpr uint32_t kShapeFollow = 7u << kShapeFollowShift;
constexpr uint32_t kFollowNone = 0;
constexpr uint32_t kFollowReset = 7;

// A bit for each slot that is left out.
constexpr uint32_t kEverySlot = 0xffffffff;
constexpr uint32_t kButTwo = ~3u;

// I2S has a frame's first bit one clock after the frame does.
constexpr uint32_t kFirstBit = 1;

// What the DMA controller is told of a stream: two words a frame, whole ones of 32 bits.
constexpr uint32_t kAdapterTwoWords = (2u << 20) | (2u << 13) | (2u << 5);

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
  ports_.write(at(kFrameHigh), kFrameBits / 2 - 1);
  ports_.write(at(kFrameLow), kFrameBits / 2 - 1);
  ports_.write(at(kClockDivider), kUndivided);
  ports_.write(at(kPinsClock), (number_ + 1) << kPinsClockShift);
  ports_.change(at(kPins), kPinsClocks, kPinsClocks);
  ports_.write(at(kFrameClock), number_ + 1);
  ports_.change(at(kFrameStatus), kStatusOn, kStatusOn);
  ports_.change(at(kStatus), kStatusOn, kStatusOn);
}

void Port::stopClocks() {
  ports_.change(at(kFrameStatus), kStatusOn, 0);
  ports_.change(at(kStatus), kStatusOn, 0);
  ports_.change(at(kPins), kPinsClocks, 0);
  ports_.write(at(kPinsClock), 0);
}

void Port::prepare(Direction direction) {
  const auto &way = wayOf(direction);
  auto playing = direction == Direction::kPlay;
  ports_.write(at(way.unit + way.shape), kShapeTwoSlots | kShapeWidth32 | way.shapeFixed |
                                             ((number_ + 1) << kShapeFollowShift));
  ports_.write(at(way.unit + way.firstBit), kFirstBit);
  ports_.write(at(way.unit + way.slots), kEverySlot);
  ports_.write(at(way.unit + way.slots + 4), kButTwo);
  if (playing) {
    ports_.write(at(way.unit + way.slots + 8), kEverySlot);
    ports_.write(at(way.unit + way.slots + 12), kButTwo);
    ports_.write(at(kPinsSource), 1u << (number_ * 2));
    ports_.change(at(kPins), kPinsData, kPinsData);
  } else {
    // Which port's pins it takes the data from.
    ports_.write(at(way.unit + 4), 1u << number_);
  }
  adapters_.write(number_ * kAdapterStride + way.adapter, kAdapterTwoWords);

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
    ports_.change(at(kPins), kPinsData, 0);
    ports_.write(at(kPinsSource), 0);
  }
}
} // namespace desktop::apple_sound

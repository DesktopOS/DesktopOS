/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The port a Mac's display coprocessor sends to
 *   Desktop Drivers
 **********************************************************/
/*
 * Adapted from the display driver of Asahi Linux, drivers/gpu/drm/apple, under its MIT license.
 * Copyright 2021 Alyssa Rosenzweig
 * Copyright The Asahi Linux Contributors
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice (including the next
 * paragraph) shall be included in all copies or substantial portions of the
 * Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 */
#include "port.h"

#include <algorithm>
#include <cstring>

namespace desktop::apple_dcp {
namespace {
// What its service for the port calls.
enum class Function : uint32_t {
  kMostStrength = 2,
  kSetStrength = 3,
  kStrength = 4,
  kWillChange = 5,
  kChanged = 6,
  kFastestRate = 7,
  kRate = 8,
  kSetRate = 9,
  kMostLanes = 10,
  kSetLanes = 12,
  kVariesRate = 13,
  kTellsOfDisplay = 18,
};

// What each begins with is whether it failed, and the numbers it is about are from here on.
constexpr size_t kNumbers = 16;

constexpr uint32_t kFastest = 0x1e;
constexpr uint32_t kMost = 4;
constexpr uint32_t kStrongest = 3;

// How long the lanes have to settle once they are changed, in milliseconds.
constexpr uint32_t kSettling = 10;

// Where among the numbers how strongly the lanes send is.
constexpr size_t kStrengths[2] = {4, 6};

uint32_t number(std::span<const uint8_t> bytes, size_t at) {
  uint32_t value = 0;
  if (at + sizeof(value) <= bytes.size()) {
    std::memcpy(&value, bytes.data() + at, sizeof(value));
  }
  return value;
}

void put(std::span<uint8_t> bytes, size_t at, uint32_t value) {
  if (at + sizeof(value) <= bytes.size()) {
    std::memcpy(bytes.data() + at, &value, sizeof(value));
  }
}

constexpr size_t numbered(size_t index) { return kNumbers + index * sizeof(uint32_t); }

// The groups and commands of its services.
constexpr uint16_t kPort = 0;
constexpr uint32_t kRequest = 6;
constexpr uint32_t kRelease = 7;
constexpr uint32_t kConnect = 11;
constexpr uint16_t kDisplay = 1;
constexpr uint32_t kEdid = 7;

constexpr size_t kConnectSize = 32;
constexpr size_t kRequestSize = 16;

constexpr uint32_t targetOf(uint32_t phy) { return (1u << 15) | (phy << 4); }

// What the EDID is asked for with, and comes after: how large it may be, how large it is, and eight
// bytes of something else.
constexpr size_t kEdidHeader = 48;
constexpr size_t kEdidSizeAt = 32;
constexpr size_t kEdidBefore = 8;
constexpr size_t kLargestEdid = 0x8000;
constexpr size_t kEdidBlock = 128;
constexpr size_t kEdidExtensions = 126;
} // namespace

uint32_t Link::answer(uint32_t function, std::span<const uint8_t> input,
                      std::span<uint8_t> output) {
  switch (static_cast<Function>(function)) {
  case Function::kMostStrength:
    put(output, numbered(0), kStrongest);
    put(output, numbered(1), kStrongest);
    return 0;
  case Function::kSetStrength:
    std::copy_n(input.begin(), std::min(input.size(), output.size()), output.begin());
    put(output, 0, 0);
    for (size_t i = 0; i < std::size(strength_); ++i) {
      strength_[i] = number(input, numbered(kStrengths[i]));
    }
    return 0;
  case Function::kStrength:
    // It is told how many lanes there are in the place of whether it failed.
    std::copy_n(input.begin(), std::min(input.size(), output.size()), output.begin());
    put(output, 0, kMost);
    for (size_t i = 0; i < std::size(strength_); ++i) {
      put(output, numbered(kStrengths[i]), strength_[i]);
    }
    put(output, numbered(kStrengths[0] + 1), 0);
    return 0;

  case Function::kFastestRate:
    put(output, numbered(0), kFastest);
    return 0;
  case Function::kRate:
    put(output, numbered(0), rate_);
    return 0;
  case Function::kSetRate: {
    auto rate = number(input, numbered(0));
    if (rate && !lanes_.setRate(rate)) {
      rate = 0;
      put(output, 0, 1);
    }
    rate_ = rate;
    put(output, numbered(0), rate);
    return 0;
  }

  case Function::kMostLanes:
    put(output, numbered(0), kMost);
    return 0;
  case Function::kSetLanes: {
    auto count = number(input, numbered(0));
    if ((count > kMost) || (count == 3)) {
      count = 0;
      put(output, 0, 1);
    }
    count_ = count;
    put(output, numbered(0), count);
    return 0;
  }

  // No: the rate stays what it is, and a pin says that there is a display.
  case Function::kVariesRate:
  case Function::kTellsOfDisplay:
    return 0;

  case Function::kWillChange:
    return 0;
  case Function::kChanged:
    return kSettling;

  // What is only for the driver to know is told back to it.
  default:
    std::copy_n(input.begin(), std::min(input.size(), output.size()), output.begin());
    put(output, 0, 0);
    return 0;
  }
}

Request connectTo(uint32_t phy) {
  Request request{.group = kPort, .command = kConnect, .input = {}, .size = kConnectSize};
  request.input.resize(2 * sizeof(uint32_t));
  put(request.input, sizeof(uint32_t), targetOf(phy));
  return request;
}

bool connectedTo(uint32_t phy, std::span<const uint8_t> output) {
  return number(output, sizeof(uint32_t)) == targetOf(phy);
}

Request requestDisplay() {
  return {.group = kPort, .command = kRequest, .input = {}, .size = kRequestSize};
}

Request releaseDisplay() {
  return {.group = kPort, .command = kRelease, .input = {}, .size = kRequestSize};
}

Request readEdid() {
  Request request{.group = kDisplay,
                  .command = kEdid,
                  .input = {},
                  .size = kEdidHeader + kEdidBefore + kLargestEdid};
  request.input.resize(kEdidHeader);
  put(request.input, 0, kEdidBefore + kLargestEdid);
  return request;
}

std::vector<uint8_t> edidIn(std::span<const uint8_t> output) {
  constexpr auto kFirst = kEdidHeader + kEdidBefore;
  auto size = size_t{number(output, kEdidSizeAt)};
  if ((output.size() < kFirst + kEdidBlock) || (size < kEdidBefore) ||
      (size - kEdidBefore > output.size() - kFirst) ||
      (size - kEdidBefore != (size_t{1} + output[kFirst + kEdidExtensions]) * kEdidBlock)) {
    return {};
  }
  auto edid = output.subspan(kFirst, size - kEdidBefore);
  return {edid.begin(), edid.end()};
}

// The crossbar has a side that displays write to and one that the PHY's outputs read from, whose
// clocks are turned on one by one. What each bit is for is known only in part.
void connectCrossbar(CrossbarRegisters &registers) {
  constexpr uint32_t kWriteClock = 0x000;
  constexpr uint32_t kWriteOff = 0x004;
  constexpr uint32_t kWriteOn = 0x008;
  constexpr uint32_t kReadClock = 0x020;
  constexpr uint32_t kReadOff = 0x028;
  constexpr uint32_t kReadOn = 0x02c;
  constexpr uint32_t kOutputClock = 0x040;
  constexpr uint32_t kOutputOff = 0x048;
  constexpr uint32_t kOutputOn = 0x04c;
  constexpr uint32_t kDisplays = 0x050;
  constexpr uint32_t kSelect = 0x060;
  constexpr uint32_t kOutputs = 0x070;
  constexpr uint32_t kTuning = 0xc00;

  // For an M1 Pro.
  constexpr uint32_t kTuned = 5;

  // Which display each of the PHY's two halves has: the first, zero.
  constexpr uint32_t kSelectPhy = 0xf00f00;
  constexpr uint32_t kDisplay = 1u << 0;
  constexpr uint32_t kPhy = 1u << 8;
  constexpr uint32_t kPause = 10;

  auto set = [&](uint32_t at, uint32_t bits) { registers.write(at, registers.read(at) | bits); };
  auto clear = [&](uint32_t at, uint32_t bits) { registers.write(at, registers.read(at) & ~bits); };
  registers.write(kTuning, kTuned);
  (void)registers.read(kTuning);

  set(kOutputOff, kPhy);
  clear(kOutputOn, kPhy);
  clear(kOutputClock, kPhy);
  clear(kOutputs, kPhy);

  // As the boot loader may have left it.
  set(kWriteOff, kDisplay);
  set(kReadOff, kDisplay);
  clear(kWriteOn, kDisplay);
  clear(kReadOn, kDisplay);
  clear(kWriteClock, kDisplay);
  clear(kReadClock, kDisplay);
  clear(kDisplays, kDisplay);
  clear(kSelect, kSelectPhy);

  clear(kWriteOff, kDisplay);
  clear(kReadOff, kDisplay);
  clear(kOutputOff, kPhy);
  set(kWriteOn, kDisplay);
  set(kReadOn, kDisplay);
  set(kOutputOn, kPhy);
  set(kWriteClock, kDisplay);
  set(kReadClock, kDisplay);
  set(kOutputClock, kPhy);
  set(kOutputs, kPhy);
  set(kDisplays, kDisplay);

  // The connection comes up only once this clock has been off for a moment.
  clear(kReadClock, kDisplay);
  registers.pause(kPause);
  set(kReadClock, kDisplay);
}
} // namespace desktop::apple_dcp

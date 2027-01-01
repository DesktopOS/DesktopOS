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
#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <vector>

// What the coprocessor that runs an HDMI port and its driver say to each other about the port. It
// sends DisplayPort, which a chip on the board makes HDMI of. It agrees on the lanes and their rate
// with that chip by itself, and has the driver do what is to be done to the PHY. See
// drivers/README.md#a-macs-hdmi-port.
namespace desktop::apple_dcp {
// The lanes, as the coprocessor asks for them.
class Lanes {
public:
  virtual ~Lanes() = default;

  // Has each carry so many times 270 Mbit/s. False if it cannot.
  virtual bool setRate(uint32_t rate) = 0;
};

// Answers the calls of the coprocessor's service for the port.
class Link {
public:
  explicit Link(Lanes &lanes) : lanes_(lanes) {}

  // See Services::Host::asked.
  uint32_t answer(uint32_t function, std::span<const uint8_t> input, std::span<uint8_t> output);

  // Whether it has agreed on lanes with what is connected, and how many and at what rate.
  bool up() const { return count_ != 0; }
  uint32_t count() const { return count_; }
  uint32_t rate() const { return rate_; }

  // Before something is connected.
  void forget() { count_ = 0; }

private:
  Lanes &lanes_;
  uint32_t rate_ = 0;
  uint32_t count_ = 0;

  // How strongly the lanes send, which the PHY is never told.
  uint32_t strength_[2] = {};
};

// A call of one of its services: the function, what it is given, and how large that is.
struct Request {
  uint16_t group = 0;
  uint32_t command = 0;
  std::vector<uint8_t> input;
  size_t size = 0;
};

// Connects it to PHY number `phy`, whose answer is checked with connectedTo; asks it for a display
// there, and lets go of that.
Request connectTo(uint32_t phy);
bool connectedTo(uint32_t phy, std::span<const uint8_t> output);
Request requestDisplay();
Request releaseDisplay();

// The display's EDID. Empty for an answer that has none, or not a whole one.
Request readEdid();
std::vector<uint8_t> edidIn(std::span<const uint8_t> output);

// The registers of what connects displays to a PHY.
class CrossbarRegisters {
public:
  virtual ~CrossbarRegisters() = default;
  virtual uint32_t read(uint32_t at) = 0;
  virtual void write(uint32_t at, uint32_t value) = 0;
  virtual void pause(uint32_t microseconds) = 0;
};

// What of them is used.
constexpr uint64_t kCrossbarSize = 0xc04;

// Connects the PHY to the first display coprocessor after the built-in display's.
void connectCrossbar(CrossbarRegisters &registers);
} // namespace desktop::apple_dcp

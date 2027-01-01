/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The PHY of a Mac's USB-C or HDMI port
 *   Desktop Drivers
 **********************************************************/
/*
 * Adapted from Linux's drivers/phy/apple/atc.c, under its BSD-2-Clause license.
 * Copyright (C) The Asahi Linux Contributors
 * Author: Sven Peter <sven@kernel.org>
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *
 * 1. Redistributions of source code must retain the above copyright notice,
 *    this list of conditions and the following disclaimer.
 *
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
 * LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 * POSSIBILITY OF SUCH DAMAGE.
 */
#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

// What turns the lanes of a USB-C port into the signals of the USB controller behind it, whose
// reset it holds too, or those of a display coprocessor. A MacBook Pro's HDMI port has one as well.
// Kept apart from the drivers so it can be tested on the build machine, which stands in for the
// registers.
namespace desktop::apple_phy {
// The PHY's register windows, in the order its devicetree node has them, and the controller's.
enum class Window : uint8_t { kCore, kDisplayPort, kFabric, kUsb2, kPipe, kController };
constexpr size_t kPhyWindows = 5;

// What a window has to hold at least for the registers used here.
constexpr std::array<uint64_t, kPhyWindows> kPhyWindowSizes = {0x20400, 0x4004, 4, 0x20, 0x24};

class Registers {
public:
  virtual ~Registers() = default;

  virtual uint32_t read(Window window, uint32_t at) = 0;
  virtual void write(Window window, uint32_t at, uint32_t value) = 0;
  virtual void pause(uint32_t microseconds) = 0;

  // Sets the bits of `mask` to those of `value`, and leaves the others.
  void change(Window window, uint32_t at, uint32_t mask, uint32_t value) {
    write(window, at, (read(window, at) & ~mask) | value);
  }
  void set(Window window, uint32_t at, uint32_t bits) { change(window, at, 0, bits); }
  void clear(Window window, uint32_t at, uint32_t bits) { change(window, at, bits, 0); }

  // Waits until the bits of `mask` are `value`, and says whether they came to be.
  bool await(Window window, uint32_t at, uint32_t mask, uint32_t value, uint32_t microseconds);
};

// A bit field the machine's firmware calibrated: where it is, its bits, and what they are to be.
struct Tuning {
  uint32_t at = 0;
  uint32_t mask = 0;
  uint32_t value = 0;
};
using Tunings = std::vector<Tuning>;

// A devicetree property listing them, each three big-endian numbers. Nothing for one that is not
// that, or that leaves a window of `size` bytes.
std::optional<Tunings> parseTunings(std::span<const uint8_t> bytes, uint64_t size);

// The calibration of each part. The lanes' are for the mode a lane is in.
struct Calibration {
  Tunings fabric;
  std::array<Tunings, 2> common;
  std::array<Tunings, 2> usbLane;
  std::array<Tunings, 2> displayLane;
};

// What the port's four fast lanes carry. USB 2 has wires of its own, which work in every mode.
enum class Lanes : uint8_t { kNone, kUsb3, kDisplay };

// How fast each lane carries DisplayPort: 1.62, 2.7, 5.4 or 8.1 Gbit/s.
enum class DisplayRate : uint8_t { kRbr, kHbr, kHbr2, kHbr3 };

class Phy {
public:
  Phy(Registers &registers, Calibration calibration)
      : registers_(registers), calibration_(std::move(calibration)) {}

  // Turns everything off, whatever state it was in, with the controller held in reset.
  void rest();

  // Powers the PHY and sets its lanes up, swapped if the plug is in the other way up. The PHY has
  // to be off. False if it did not come on.
  bool start(Lanes lanes, bool flipped);

  // Makes the USB 2 wires a host's.
  void host();

  // Lets the controller out of its reset.
  void release();

  // Connects the controller to the fast lanes, once it is a host. With USB 2 alone it stays with
  // the stand-in the PHY has for them. False if they could not be connected, and it has USB 2
  // alone.
  bool connect();

  // Whether the PHY answered its self-test as it was connected. One that did not may still work.
  bool tested() const { return tested_; }

  // Has the lanes carry DisplayPort at `rate`, started as kDisplay. False if the PHY did not do so.
  bool setRate(DisplayRate rate);

  // Turns the PHY off, and holds the controller in reset.
  void stop();

private:
  void tune(Window window, const Tunings &tunings);
  void usb2Off();
  void usb2On();
  bool powerOff();
  bool powerOn();
  void configureLanes(Lanes lanes, bool flipped);
  void setLane(unsigned lane, bool display);
  void sideChannelOn();
  bool commandPll(uint32_t command);
  void driveLane(unsigned lane, DisplayRate rate);
  void selectPipe(uint32_t data, uint32_t clock);
  bool lockPipe();
  void unlockPipe();
  void holdDetection();
  bool disconnect();

  Registers &registers_;
  Calibration calibration_;
  Lanes lanes_ = Lanes::kNone;
  std::optional<DisplayRate> rate_;
  bool tested_ = true;
};
} // namespace desktop::apple_phy

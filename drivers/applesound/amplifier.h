/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The amplifier of a Mac's speaker
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "../speakers/protection.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

// What the Texas Instruments SN012776 that drives one of a Mac's speakers is told over I2C. It
// takes one slot of the frames port.h sends, and answers with what it measures in two others. A
// register has an address of 7 bits on one of 256 pages, and 8 bits. See
// drivers/audio.md#a-macs-speakers.
namespace desktop::apple_sound::amplifier {
// On every page, which page is used next.
constexpr uint8_t kPage = 0x00;

// Forgets everything it was told, once 1 is written.
constexpr uint8_t kReset = 0x01;

// How long it takes to start once its pin lets it run or it was reset, and to go quiet and off, in
// microseconds.
constexpr uint32_t kStartTime = 2000;
constexpr uint32_t kQuietTime = 7000;
constexpr uint32_t kOffTime = 3000;

// What it does: it plays and measures, or plays silence and measures, or nothing.
constexpr uint8_t kPower = 0x02;
enum class Power : uint8_t { kPlaying = 0x80, kSilent = 0x81, kOff = 0x9a };

// Bits of a register to set.
struct Setting {
  uint8_t page;
  uint8_t address;
  uint8_t mask;
  uint8_t value;
};

// What a speaker's has to hold for its protection to be right: off as yet, how much louder it makes
// what it is sent, what it leaves out, and its slots. Asked for before every time it is turned on.
std::vector<Setting> vital(const speakers::Machine &machine, size_t speaker);

// What else a Mac's are told: how they take the battery's voltage falling, what they do after a
// fault, and values nobody has documented.
std::vector<Setting> others(const speakers::Machine &machine, size_t speaker);

// More that nobody has documented, which is written in this order and not read back: some of it is
// written twice, and some opens a page that is shut again at the end.
std::span<const Setting> sequence();

// A fault over which an amplifier turns itself off. It keeps the bit until the register is read.
struct Fault {
  uint8_t address;
  uint8_t bits;
  const char *what;
};
std::span<const Fault> faults();
} // namespace desktop::apple_sound::amplifier

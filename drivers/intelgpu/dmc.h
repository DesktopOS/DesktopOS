/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel display microcontroller firmware
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

// The display microcontroller's firmware, as Linux's intel_dmc.c reads a file of it: a CSS header,
// a package header naming each DMC's image, and each image's header, register list and program.
// The main DMC saves and restores the display engine across the DC5 and DC6 power states, and
// one per pipe runs that pipe's flip queue and DC balancing, which this driver does not use.
// Parsing is arithmetic on bytes, so it is tested on the build machine (display_test.cpp); the
// loading is Engine's. See drivers/intelgpu/README.md.
namespace desktop::intel_gpu::dmc {

// The DMCs a file can carry: the main one, then pipes A to D's.
inline constexpr unsigned kMain = 0;
inline constexpr unsigned kIdentifiers = 5;

struct Image {
  bool present = false;
  // Where the program is written, and the program itself in dwords.
  uint32_t start = 0;
  std::vector<uint32_t> program;
  // The registers written after it, with their values as Linux writes them: a pipe DMC's event
  // controls with their events made FALSE, so no pipe DMC runs until a driver asks it to.
  std::vector<std::pair<uint32_t, uint32_t>> registers;
};

struct Firmware {
  // The CSS header's version, major in the high half.
  uint32_t version = 0;
  Image images[kIdentifiers];
};

// The file's images whose stepping matches every stepping, as the files Intel publishes for
// display 30 mark each of theirs; Linux matches a step by name, which this driver does not read.
// Nothing if the file is malformed or has no main DMC; `failure` says why.
std::optional<Firmware> parse(std::span<const uint8_t> file, std::string &failure);

// DMC_EVT_CTL's value with its event disabled, as dmc_evt_ctl_disable leaves it: the enable bit,
// which cannot be cleared once set, kept, and the event FALSE on a rising edge.
inline constexpr uint32_t disabledEvent(uint32_t control) {
  return (control & (1u << 31)) | (3u << 16) | (1u << 8);
}

// Each DMC's register block: its event handlers' programs and controls, eight each.
inline constexpr uint32_t base(unsigned identifier) {
  return (identifier == kMain) ? 0x8f000 : 0x5f000 + 0x400 * (identifier - 1);
}
inline constexpr uint32_t handlerProgram(unsigned identifier, unsigned handler) {
  return base(identifier) + 0x004 + 4 * handler;
}
inline constexpr uint32_t handlerControl(unsigned identifier, unsigned handler) {
  return base(identifier) + 0x034 + 4 * handler;
}
inline constexpr unsigned kHandlers = 8;
} // namespace desktop::intel_gpu::dmc

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Mac model: a port's PHY
 *   Desktop Tools
 **********************************************************/
#pragma once
#include <stdint.h>

// What is between a USB-C port's plug, or what makes HDMI of DisplayPort, and the devices that send
// and receive there. Most of its registers only keep what is written to them. What has rules of its
// own is its power, the pipe to the USB controller and the clock of a display. Each device that has
// one takes its lock around every call.
namespace desktop::macmodel {
// Registers that were written, and their values. The rest read as zero.
class Kept {
public:
  uint32_t at(uint64_t address) const;
  void set(uint64_t address, uint32_t value);

private:
  static constexpr uint32_t kMost = 256;
  struct Each {
    uint64_t address;
    uint32_t value;
  };
  Each each_[kMost] = {};
  uint32_t count_ = 0;
};

class Phy {
public:
  // Its windows are where they are for any of the Mac's, from `base` on.
  constexpr explicit Phy(uint64_t base) : base_(base) {}

  bool has(uint64_t address) const;
  uint32_t read(uint64_t address) const;
  void write(uint64_t address, uint32_t value);

  // Whether it is on as a USB controller needs it, and whether that is held in reset.
  bool runs() const;
  bool holds() const;

  // How many times 270 Mbit/s its lanes carry of a display's, or zero if they do not.
  uint32_t displayRate() const;

private:
  bool inCore(uint64_t address) const;
  bool hasPower() const;
  uint32_t core(uint32_t at) const;

  uint64_t base_;
  Kept kept_;
};
} // namespace desktop::macmodel

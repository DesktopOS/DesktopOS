/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU display connectors other than the panel
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "dualmode.h"
#include "registers.h"
#include "vbios.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace desktop::amdgpu {

// One display connector other than the panel's, and what is plugged into it.
struct Connector {
  DisplayPath path;
  // Its output's identifier: 1 for the first after the panel's, in the video BIOS's order.
  uint32_t identifier = 0;
  // As Linux names it: by type, counted from 1, as "DP-1".
  std::string name;

  // Whether the hot plug pin says something is connected, the adaptor the connector goes through,
  // if any, and the connected display's EDID, if it could be read.
  bool connected = false;
  std::optional<DualModeAdaptor> adaptor;
  std::vector<uint8_t> edid;

  // The pin's settings as firmware left them, which waking loses.
  uint32_t hpdControl = 0;
};

// The display connectors besides the panel's, from the video BIOS: each one's hot plug pin read
// and its interrupt armed for the next change, and what is plugged in identified through its DDC
// line. Nothing here lights them. See The HDMI port in the README.
class Connectors {
public:
  // The paths other than `panel`'s pin, in order, with their pins enabled as amdgpu enables them.
  Connectors(const Mmio &mmio, std::span<const DisplayPath> paths, std::optional<unsigned> panel);

  std::span<const Connector> all() const { return connectors_; }

  // Reads every connector and arms each pin's interrupt for its next change. True if anything
  // changed. Holds the thread while it reads EDIDs, about 30 ms a display.
  bool detect();

  // After waking or a reset, which lose the pins' settings: each put back, then detect.
  bool restore();

  // The hot plug interrupt for pin `pin`, from 0, as the interrupt arrives: acknowledged, and armed
  // for the opposite of what the pin shows now, so its level does not raise it again at once.
  void acknowledge(unsigned pin);

  // Then, outside the interrupt's handling: the pin's connector read again and armed. True if
  // anything changed.
  bool interrupted(unsigned pin);

private:
  bool read(Connector &connector);
  void arm(const Connector &connector);

  const Mmio &mmio_;
  std::vector<Connector> connectors_;
};
} // namespace desktop::amdgpu

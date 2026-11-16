/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU video BIOS
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "atom.h"
#include "registers.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace desktop::amdgpu {

// Where the board wired one of its display connectors, from the video BIOS's display object table,
// as amdgpu's display core resolves it: the connector, the encoder whose transmitter drives it, and
// the pins behind its hot plug detect and DDC records, through the GPIO pin table.
struct DisplayPath {
  // The connector's and encoder's object IDs (ObjectID.h), whole.
  uint16_t connector = 0;
  uint16_t encoder = 0;
  // The transmitter, 0 for UNIPHY A, which is also the DIG and DP encoder instance driving it.
  unsigned transmitter = 0;
  // The hot plug detect block from 0; AtomBIOS numbers them from 1.
  unsigned hpd = 0;
  // The AUX channel from 0, which is the DDC line from 1 less one, and the I2C engine's line.
  unsigned aux = 0;

  // ObjectID.h's connector types this driver tells apart.
  static constexpr uint8_t kHdmi = 0x0c;
  static constexpr uint8_t kDisplayPort = 0x13;
  static constexpr uint8_t kEdp = 0x14;
  uint8_t type() const { return static_cast<uint8_t>(connector & 0xff); }
};

// The video BIOS of an APU, which the system firmware hands to the operating system in ACPI's VFCT
// table (UEFI_ACPI_VFCT in amdgpu_bios.c), since an APU has no option ROM of its own.
class VideoBios {
public:
  // The image in `vfct`, the whole VFCT table, for the function with this vendor and device ID.
  // Empty, with `error` set, if none is there or it is not an AtomBIOS image.
  static std::optional<VideoBios> fromVfct(std::span<const uint8_t> vfct, uint16_t vendor,
                                           uint16_t device, std::string &error);

  AtomBios &atom() { return atom_; }
  const AtomBios &atom() const { return atom_; }

  // Every display path whose encoder is a UNIPHY and whose records name a hot plug pin and a DDC
  // line this driver knows, in the table's order. Empty, with `why` set, if the table is missing or
  // of a version this driver does not read.
  std::vector<DisplayPath> displayPaths(const Mmio &mmio, std::string &why) const;

  // The first display path whose connector is eDP. Empty, with `why` set, if there is none.
  std::optional<DisplayPath> embeddedPanel(const Mmio &mmio, std::string &why) const;

  // The clocks firmware_info gives for asic_init, in units of 10 kHz.
  uint32_t bootupEngineClock() const { return bootupEngineClock_; }
  uint32_t bootupMemoryClock() const { return bootupMemoryClock_; }

private:
  explicit VideoBios(AtomBios atom) : atom_(std::move(atom)) {}

  AtomBios atom_;
  uint32_t bootupEngineClock_ = 0;
  uint32_t bootupMemoryClock_ = 0;
};
} // namespace desktop::amdgpu

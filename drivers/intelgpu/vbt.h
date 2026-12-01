/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel Video BIOS Table
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>

// The Video BIOS Table firmware leaves in the ACPI OpRegion, as Linux's intel_opregion.c finds it
// and intel_bios.c reads the built-in panel's part of it: which panel entry is this machine's, its
// panel power sequencing, its backlight PWM, and the eDP port's child device. Arithmetic on bytes
// only, so it is tested on the build machine (vbt_test.cpp). See drivers/intelgpu/README.md.
namespace desktop::intel_gpu::vbt {

// The OpRegion's header and the ASLE mailbox's fields that say where the VBT is.
inline constexpr size_t kOpRegionSize = 0x2000;
inline constexpr char kOpRegionSignature[] = "IntelGraphicsMem";

// Where the VBT is, given the OpRegion's 8 KiB: an offset into them (mailbox 4), or a separate
// region of `size` bytes `offset` past ASLS (RVDA from OpRegion 2.1), or `physical` for
// OpRegion 2.0, whose RVDA is a physical address. Nothing if the OpRegion is not one.
struct Location {
  enum class Kind { kMailbox, kRelative, kPhysical } kind = Kind::kMailbox;
  uint64_t offset = 0;
  size_t size = 0;
};
std::optional<Location> locate(std::span<const uint8_t> opRegion);

// The VBT's length if `bytes` start with a valid one, as intel_bios_is_valid_vbt checks it: the
// signature, and the header and BDB within the buffer. Its checksum is not checked, as Linux does
// not check it.
std::optional<size_t> valid(std::span<const uint8_t> bytes);

// The panel power sequencer's delays, in units of 100 microseconds: T1+T3 power up, T8 backlight
// on after power, T9 backlight off before power, T10 power down, T11+T12 power cycle.
struct PowerSequence {
  uint32_t powerUp = 0;
  uint32_t backlightOn = 0;
  uint32_t backlightOff = 0;
  uint32_t powerDown = 0;
  uint32_t powerCycle = 0;
};

// The built-in panel as the VBT describes it.
struct Panel {
  // The VBT's version (its BDB header's) and the panel entry chosen, 0 to 15.
  uint16_t version = 0;
  unsigned index = 0;
  // How the entry was chosen: "the VBT", "the EDID's PNP ID" or "the default".
  const char *chosenBy = "the default";

  PowerSequence power;

  // The backlight: driven by the display's PWM, at `pwmHz`, on controller 0 or 1, never below
  // `minimum` of 255. Nothing when the VBT gives the panel no PWM backlight.
  struct Backlight {
    uint32_t pwmHz = 200;
    uint32_t minimum = 0;
    unsigned controller = 0;
  };
  std::optional<Backlight> backlight;

  // The eDP child device: the DDI port (0 is A) and AUX channel (0 is A) VBT gives it, and the
  // fastest link rate it allows, in kHz of link symbol clock (540000 for 5.4 Gbps), zero for no
  // limit; and the eDP rates it rejects, bit 0 1.62 Gbps up to bit 11 20 Gbps.
  bool edp = false;
  unsigned port = 0;
  unsigned aux = 0;
  uint32_t maxLinkRateKhz = 0;
  uint16_t rejectedRates = 0;
};

// Reads the panel's part of a valid VBT. `edid` is the panel's EDID, whose product identification
// chooses the entry where the VBT says to match by it, as get_panel_type does; without it such a
// VBT gives entry 0. Nothing if the VBT is not valid.
std::optional<Panel> read(std::span<const uint8_t> vbt, std::span<const uint8_t> edid = {});

// The eDP link rates the rejected-rates bits name, in kHz of link symbol clock.
inline constexpr uint32_t kEdpRates[] = {162000, 216000, 243000, 270000,  324000,  432000,
                                         540000, 675000, 810000, 1000000, 1350000, 2000000};
} // namespace desktop::intel_gpu::vbt

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What lighting a display takes
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "../displayport/dpcd.h"
#include "mode.h"
#include "phy.h"
#include "registers.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <display/color.h>
#include <display/edid.h>
#include <optional>
#include <string>

namespace desktop::intel_gpu {

// What a plane scans out: a surface's address, its stride in bytes, its format as PLANE_CTL holds
// it, and whether it is in Tile4, which the plane reaches through a display page table
// (README.md#tiled-surfaces) whose GGTT address is the address, rather than linear in the GGTT.
struct Surface {
  uint32_t address = 0;
  uint32_t stride = 0;
  uint32_t format = reg::kPlaneFormatXrgb8888;
  bool tiled = false;
  // Tiled and compressed, its metadata in flat CCS (I915_FORMAT_MOD_4_TILED_LNL_CCS), which the
  // plane decompresses as it reads.
  bool compressed = false;
};

// Everything lighting a display at one mode takes: the mode, the link to its sink, and the memory
// its pipe reads.
struct Plan {
  display::Timing timing;
  unsigned bitsPerPixel = 24;
  mode::Link link;
  mode::Ratios ratios;
  mode::Transcoder transcoder;
  // The fixed refresh's timing generator, and where the display takes it, the variable one's.
  mode::Refresh fixed;
  std::optional<mode::Refresh> variable;
  dp::Capabilities sink;
  // What the display is told of the picture where it is lit in HDR.
  std::optional<display::color::HdrDisplay> hdr;
  // Whether the display takes the sound the driver's codec sends it (Audio).
  bool sound = false;
  // The scanout surfaces' GGTT addresses and their stride.
  std::array<uint32_t, 2> surfaces{};
  uint32_t stride = 0;
  // The cursor's two pictures' GGTT addresses, each kCursorBytes, or zero where there is no memory
  // for them.
  std::array<uint32_t, 2> cursors{};
  // Where frame buffer compression's CFB goes: its offset in stolen memory and the most it may
  // take there. The plane is not compressed where that is zero, as only pipe A's can be.
  uint32_t compressedBase = 0;
  uint32_t compressedCapacity = 0;

  // The link's rate and lanes, and what the transcoder makes of the mode over it.
  void setLink(const mode::Link &chosen) {
    link = chosen;
    ratios = mode::ratios(timing, link, bitsPerPixel);
  }
  // The mode, whose timings do not depend on the link.
  void setTiming(const display::Timing &chosen) {
    timing = chosen;
    transcoder = mode::transcoder(timing);
    fixed = mode::refresh(timing);
  }
  // Variable refresh where the display takes it at the mode, whose sink is set first, as
  // intel_vrr_is_capable and _is_in_range allow it: one that ignores the MSA's timing and is not
  // behind a branch device, whose EDID gives continuous frequencies over a range more than 10 Hz
  // wide that the mode's is in.
  void setVariable(const display::Edid &edid) {
    auto refresh = timing.refreshMillihertz();
    if (sink.ignoresMsaTiming() && !sink.branch() && edid.continuousFrequencies &&
        edid.minimumVerticalHz && (edid.maximumVerticalHz > edid.minimumVerticalHz + 10) &&
        (refresh >= edid.minimumVerticalHz * 1000) &&
        (refresh <= (edid.maximumVerticalHz + 1) * 1000)) {
      variable = mode::refresh(timing, edid.minimumVerticalHz);
    }
  }
  // The slowest refresh of the variable one, in thousandths of a hertz, or zero for none.
  uint32_t minimumMillihertz() const { return variable ? variable->minimumMillihertz : 0; }
  // The refresh as "120.001 Hz, variable down to 30.000 Hz".
  std::string describeRefresh() const {
    auto refresh = timing.refreshMillihertz();
    auto slowest = minimumMillihertz();
    char text[64];
    auto used = snprintf(text, sizeof(text), "%u.%03u Hz", refresh / 1000, refresh % 1000);
    if (slowest) {
      snprintf(text + used, sizeof(text) - used, ", variable down to %u.%03u Hz", slowest / 1000,
               slowest % 1000);
    }
    return text;
  }
};

// The panel power sequencer's delays, in milliseconds, as pps_init_delays takes them: the larger of
// the registers firmware left and the VBT's, or eDP's limits where both are zero.
struct PanelDelays {
  uint32_t powerUp = 210;
  uint32_t backlightOn = 50;
  uint32_t backlightOff = 50;
  uint32_t powerDown = 500;
  uint32_t powerCycle = 510;
};

// The built-in panel's, decided once at bind from its EDID, DPCD and VBT.
struct PanelPlan : Plan {
  C10Pll pll{};
  PanelDelays delays;
  // The backlight's PWM period and floor in cycles of its clock.
  uint32_t pwmPeriod = 0;
  uint32_t pwmFloor = 0;
};
} // namespace desktop::intel_gpu

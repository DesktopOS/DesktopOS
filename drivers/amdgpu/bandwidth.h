/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The display engine's bandwidth and deadlines
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "registers.h"

#include <cstdint>
#include <display/edid.h>
#include <span>
#include <string>
#include <vector>

// What DCN 1.0's hub needs to fetch every lit display's picture in time, worked out as amdgpu's
// display core works it out for every lit display together (dcn_validate_bandwidth): the voltage
// level and clocks the displays need, the hub's watermarks, and for each display's pipe its
// request sizes, delivery deadlines and time-to-urgent settings and where its timing generator
// starts each frame's fetch. The calculation itself is Linux's, vendored in dml/ (see
// dml/README.md); this is its glue, without the display core around it. Arithmetic only, so it is
// tested on the build machine against what amdgpu programmed on the laptop (bandwidth_test.cpp).
// See Working out a schedule in the README.
namespace desktop::amdgpu {

// How a display's 32-bit surface lies in memory: rows one after another, GFX9's 64K_S_X tiles, or
// those tiles carrying DCC whose metadata the display reads (TiledFormat in surfaces.h).
enum class SurfaceTiling { kLinear, kTiled, kCompressed };

// A display the hub fetches for: its mode, whether the stream is HDMI (or DisplayPort), and the
// layout of the surface it scans out, unscaled at the mode's size. `metaPitch` is the pitch of a
// compressed surface's DCC metadata, in pixels, as amdgpu's dcc.meta_pitch
// (TiledFormat::metaPitch), and zero for the others. `bits` is how many bits a component the stream
// is sent at, which sets the symbol clock HDMI needs.
struct FetchedDisplay {
  display::Timing timing;
  bool hdmi = false;
  SurfaceTiling tiling = SurfaceTiling::kLinear;
  uint32_t metaPitch = 0;
  unsigned bits = 8;
};

// The clocks the calculation chooses among, from the SMU's clock table (ClockLimits::read), each a
// list of levels in MHz, slowest first, and how many memory channels the chip has.
struct ClockLevels {
  std::vector<uint32_t> fabric;
  std::vector<uint32_t> displayController;
  uint32_t channels = 2;
};

// One pipe's part: the hub's registers, as the first pipe's (written at the lit pipe's), in the
// order hubp1_setup and then hubp1_setup_interdependent write them, and the timing generator's
// global sync.
struct Schedule {
  struct Setting {
    Register reg;
    uint32_t value;
    // The bits written; amdgpu updates the rest of a register in place where this is not all of it.
    uint32_t mask = ~0u;
  };

  std::vector<Setting> hub;
  // OTG_VSTARTUP_PARAM, OTG_VUPDATE_PARAM and OTG_VREADY_PARAM, and the line of the timing
  // generator's second vertical interrupt, which amdgpu places by them
  // (dcn10_setup_vupdate_interrupt).
  uint32_t vstartup = 0;
  uint32_t vupdate = 0;
  uint32_t vready = 0;
  uint32_t verticalInterrupt2 = 0;
};

// The watermark sets' five, in order, as the hub's registers hold them.
inline constexpr unsigned kWatermarkCount = 5;

// What every lit display needs together.
struct Bandwidth {
  // False, with `why`, where the displays cannot all be fetched in time on one pipe each.
  bool supported = false;
  std::string why;

  // The voltage level the clocks are chosen at, 0 the lowest, and the clocks, in kHz: the display
  // and DPP clocks (the same: each display has its own pipe, at the display clock), the display
  // controller's and its deep sleep floor, and the data fabric's.
  unsigned voltageLevel = 0;
  uint32_t displayClockKhz = 0;
  uint32_t dppClockKhz = 0;
  uint32_t displayControllerKhz = 0;
  uint32_t deepSleepKhz = 0;
  uint32_t fabricKhz = 0;

  // The watermarks in nanoseconds (urgent, PTE and meta urgent, self refresh enter and exit, DRAM
  // clock change), and as the hub's registers take them, in its 48 MHz reference clock. All four
  // sets are given the same, as amdgpu gives them.
  uint32_t watermarkNs[kWatermarkCount] = {};
  uint32_t watermarks[kWatermarkCount] = {};

  // Each display's pipe, in the order the displays were given.
  std::vector<Schedule> pipes;
};

// The calculation for `displays`, at most four, each on a pipe of its own. A display alone is not
// split across two pipes as amdgpu splits it; where a display needs two pipes at a voltage level,
// a higher level is taken, and where none fits, the displays are not supported.
Bandwidth calculateBandwidth(std::span<const FetchedDisplay> displays, const ClockLevels &levels);

// What covers both `first` and `second`, for the same displays in other layouts: the higher
// voltage level, each clock and watermark the larger of the two, and `first`'s pipes. A pipe whose
// Presenter may flip between layouts is fetched to its layout's deadlines
// (Presenter::setDeadlines), and the hub's watermarks and clocks are shared, so they are made to
// cover either.
Bandwidth covering(const Bandwidth &first, const Bandwidth &second);

// The display clock rounded up to the MHz the SMU is asked for, and the deep sleep floor likewise:
// rv1_update_clocks' requests.
inline uint32_t megahertzFor(uint32_t kilohertz) { return (kilohertz + 999) / 1000; }
} // namespace desktop::amdgpu

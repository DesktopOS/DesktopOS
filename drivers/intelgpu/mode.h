/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel display link and timing arithmetic
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <algorithm>
#include <cstdint>
#include <display/edid.h>
#include <optional>
#include <span>
#include <vector>

// What a mode becomes on the panel's link and transcoder, as Linux's i915 and xe display code
// computes it for an 8b/10b eDP link: the link rate and lane count, the M/N ratios, the
// transcoder's timing registers, and the variable refresh timing generator's line counts.
// Arithmetic only, so it is tested on the build machine against what xe wrote on the XPS 13
// (display_test.cpp). See drivers/intelgpu/README.md.
namespace desktop::intel_gpu::mode {

// The eDP rates the C10 PHY's PLL tables cover, in kHz of link symbol clock.
inline constexpr uint32_t kSourceRates[] = {162000, 216000, 243000, 270000, 324000,
                                            432000, 540000, 675000, 810000};

// The sink's rates: eDP 1.4's table at DPCD 010h, in units of 200 kHz of bit rate, where it has
// one, and otherwise the standard rates up to its maximum (DPCD 001h). In kHz of link symbol clock.
inline std::vector<uint32_t> sinkRates(std::span<const uint8_t> table, uint8_t maxLinkRate) {
  std::vector<uint32_t> rates;
  for (size_t at = 0; at + 1 < table.size(); at += 2) {
    uint32_t value = table[at] | (table[at + 1] << 8);
    if (!value) {
      break;
    }
    rates.push_back(value * 20);
  }
  if (rates.empty()) {
    for (uint32_t rate : {162000u, 270000u, 540000u, 810000u}) {
      if (rate <= uint32_t{maxLinkRate} * 27000) {
        rates.push_back(rate);
      }
    }
  }
  return rates;
}

// A link: its rate in kHz of link symbol clock, its lane count, and for a sink with a rate table,
// the index LINK_RATE_SET takes instead of a LINK_BW_SET value.
struct Link {
  uint32_t rateKhz = 0;
  uint8_t lanes = 0;
  std::optional<uint8_t> rateIndex;

  // The data the link carries, in kilobits a second: a byte a symbol a lane.
  uint64_t kilobits() const { return uint64_t{rateKhz} * lanes * 8; }
  bool carries(const display::Timing &timing, unsigned bitsPerPixel) const {
    return uint64_t{timing.pixelClockKhz} * bitsPerPixel <= kilobits();
  }
  // LINK_BW_SET's value, in 0.27 Gbps units.
  uint8_t bandwidth() const { return static_cast<uint8_t>(rateKhz / 27000); }
};

// The slowest link that carries `timing` at `bitsPerPixel`: the rates both ends take, below the
// VBT's limit and not among those it rejects, counted up, each with its lane counts counted up to
// the sink's, as intel_dp_compute_link_config finds one. Nothing if none does.
inline std::optional<Link> slowest(std::span<const uint32_t> sink, bool rateTable, uint8_t maxLanes,
                                   uint32_t limitKhz, uint16_t rejected,
                                   const display::Timing &timing, unsigned bitsPerPixel) {
  constexpr uint32_t kVbtRates[] = {162000, 216000, 243000, 270000,  324000,  432000,
                                    540000, 675000, 810000, 1000000, 1350000, 2000000};
  for (size_t index = 0; index < sink.size(); ++index) {
    auto rate = sink[index];
    if (std::find(std::begin(kSourceRates), std::end(kSourceRates), rate) ==
        std::end(kSourceRates)) {
      continue;
    }
    if (limitKhz && (rate > limitKhz)) {
      continue;
    }
    auto named = std::find(std::begin(kVbtRates), std::end(kVbtRates), rate);
    if ((named != std::end(kVbtRates)) && (rejected & (1u << (named - std::begin(kVbtRates))))) {
      continue;
    }
    for (uint8_t lanes : {1, 2, 4}) {
      if (lanes > maxLanes) {
        break;
      }
      Link link{rate, lanes,
                rateTable ? std::optional<uint8_t>(static_cast<uint8_t>(index)) : std::nullopt};
      if (link.carries(timing, bitsPerPixel)) {
        return link;
      }
    }
  }
  return std::nullopt;
}

// The transcoder's data and link M/N, as intel_link_compute_m_n gives them for an SST stream with
// no FEC or SSC: data M/N the stream's share of the link scaled to N = 0x8000000 and reduced to fit
// 24 bits, link M/N the pixel clock over the link symbol clock with N = 0x80000.
struct Ratios {
  uint32_t dataM = 0;
  uint32_t dataN = 0;
  uint32_t linkM = 0;
  uint32_t linkN = 0;
  // The transfer unit's size less one, which goes with data M.
  static constexpr uint32_t kTransferUnit = 64;
};

inline Ratios ratios(const display::Timing &timing, const Link &link, unsigned bitsPerPixel) {
  auto ceilDiv = [](uint64_t value, uint64_t by) { return (value + by - 1) / by; };
  auto reduce = [](uint64_t &m, uint64_t &n) {
    while ((m > 0xffffff) || (n > 0xffffff)) {
      m >>= 1;
      n >>= 1;
    }
  };
  uint64_t bpp16 = bitsPerPixel * 16;
  uint64_t width = timing.width;
  // drm_dp_bw_overhead: the symbols a line's pixels fill, which for SST without DSC rounds up to a
  // whole symbol a lane.
  auto cycles = ceilDiv(width * bpp16, uint64_t{16} * 8 * link.lanes);
  auto overhead = ceilDiv(cycles * 8 * link.lanes * 1'000'000 * 16, width * bpp16);
  auto dataM =
      ceilDiv(uint64_t{timing.pixelClockKhz} * bpp16 * overhead, uint64_t{1'000'000} * 16 * 8);
  auto dataN = uint64_t{link.rateKhz} * 10 * link.lanes * 800'000 / (uint64_t{1'000'000} * 8);
  uint64_t n = 0x8000000;
  uint64_t m = dataM * n / dataN;
  reduce(m, n);
  uint64_t linkN = 0x80000;
  uint64_t linkM = uint64_t{timing.pixelClockKhz} * linkN / link.rateKhz;
  reduce(linkM, linkN);
  return {static_cast<uint32_t>(m), static_cast<uint32_t>(n), static_cast<uint32_t>(linkM),
          static_cast<uint32_t>(linkN)};
}

// The transcoder's timing registers, each two fields of value less one, as xe wrote them on the
// XPS 13: from display 30 the variable refresh timing generator times every frame, so the vertical
// total and the vertical blank's start are left zero and TRANS_VRR_* carry them.
struct Transcoder {
  uint32_t htotal = 0;
  uint32_t hblank = 0;
  uint32_t hsync = 0;
  uint32_t vtotal = 0;
  uint32_t vblank = 0;
  uint32_t vsync = 0;
  uint32_t source = 0; // PIPESRC
  // TRANS_VRR_VSYNC: where sync starts and ends, counted back from the end of the frame.
  uint32_t vrrVsync = 0;
};

inline Transcoder transcoder(const display::Timing &timing) {
  auto pair = [](uint32_t low, uint32_t high) { return ((high - 1) << 16) | (low - 1); };
  auto hsyncStart = timing.width + timing.horizontalSyncOffset;
  auto hsyncEnd = hsyncStart + timing.horizontalSyncWidth;
  auto vsyncStart = timing.height + timing.verticalSyncOffset;
  auto vsyncEnd = vsyncStart + timing.verticalSyncWidth;
  Transcoder result;
  result.htotal = pair(timing.width, timing.horizontalTotal);
  result.hblank = pair(timing.width, timing.horizontalTotal);
  result.hsync = pair(hsyncStart, hsyncEnd);
  result.vtotal = timing.height - 1;
  result.vblank = (timing.verticalTotal - 1) << 16;
  result.vsync = pair(vsyncStart, vsyncEnd);
  result.source = ((timing.width - 1) << 16) | (timing.height - 1);
  // intel_vrr's vsync_end over vsync_start: lines from sync's edges to the end of the frame.
  result.vrrVsync = ((timing.verticalTotal - vsyncEnd) << 16) | (timing.verticalTotal - vsyncStart);
  return result;
}

// The variable refresh timing generator: frames between VMIN and VMAX lines, each a line less in
// the registers, a flip line at VMIN, and a guardband of lines before each frame's end in which
// the next frame's registers latch.
struct Refresh {
  uint32_t vmin = 0;
  uint32_t vmax = 0;
  uint32_t flipline = 0;
  uint32_t guardband = 0;
  // The slowest refresh this gives, in thousandths of a hertz.
  uint32_t minimumMillihertz = 0;
};

// TRANS_SET_CONTEXT_LATENCY, the lines from the vertical blank's start in which the registers
// latch, which xe sets to one.
inline constexpr uint32_t kContextLatency = 1;

// Fixed refresh, where every frame is the mode's vertical total, as
// intel_vrr_set_fixed_rr_timings gives it; or variable down to `minimumHz`, whose frames reach the
// lines intel_vrr_compute_vmax gives. The guardband is the whole vertical blank less the context
// latency, intel_vrr_max_vblank_guardband, rather than xe's optimized guardband, which needs its
// prefill model.
inline Refresh refresh(const display::Timing &timing, uint32_t minimumHz = 0) {
  Refresh result;
  auto vtotal = timing.verticalTotal;
  uint32_t vmax = vtotal;
  if (minimumHz) {
    vmax = std::max<uint32_t>(static_cast<uint32_t>(uint64_t{timing.pixelClockKhz} * 1000 /
                                                    (uint64_t{timing.horizontalTotal} * minimumHz)),
                              vtotal);
  }
  result.vmin = vtotal - 1;
  result.vmax = vmax - 1;
  result.flipline = vtotal - 1;
  result.guardband = vtotal - timing.height - kContextLatency;
  result.minimumMillihertz = static_cast<uint32_t>(uint64_t{timing.pixelClockKhz} * 1'000'000 /
                                                   (uint64_t{timing.horizontalTotal} * vmax));
  return result;
}
} // namespace desktop::intel_gpu::mode

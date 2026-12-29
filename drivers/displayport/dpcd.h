/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   DisplayPort sink capabilities and link choices
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <display/edid.h>
#include <optional>
#include <span>
#include <string>

// What a DisplayPort sink's DPCD says it takes, and the link choices amdgpu's display core makes
// from it for an 8b/10b link without repeaters, which every display driver here makes alike: the
// link that carries a mode, and the slower one to try when training fails. Arithmetic only, so it
// is tested on the build machine (dpcd_test.cpp). See DisplayPort displays in
// drivers/amdgpu/README.md and Monitors in drivers/intelgpu/README.md.
namespace desktop::dp {

// LINK_BW_SET's rates, in units of 0.27 Gbps a lane.
inline constexpr uint8_t kRbr = 0x06;
inline constexpr uint8_t kHbr = 0x0a;
inline constexpr uint8_t kHbr2 = 0x14;
inline constexpr uint8_t kHbr3 = 0x1e;

// DP's link rate unit as a symbol clock, in kHz: each lane carries a byte a symbol.
inline constexpr uint32_t kLinkRateUnitKhz = 27'000;

// The DPCD's addresses the drivers read and write (drm_dp.h).
namespace dpcd {
inline constexpr uint32_t kReceiverCapabilities = 0x000;
inline constexpr uint32_t kSupportedLinkRates = 0x010;
inline constexpr uint32_t kMstmCap = 0x021;
inline constexpr uint32_t kDownstreamPort0 = 0x080;
inline constexpr uint32_t kLinkBwSet = 0x100;
inline constexpr uint32_t kLaneCountSet = 0x101;
inline constexpr uint32_t kTrainingPatternSet = 0x102;
inline constexpr uint32_t kTrainingLane0Set = 0x103;
inline constexpr uint32_t kDownspreadCtrl = 0x107;
inline constexpr uint32_t kChannelCodingSet = 0x108;
inline constexpr uint32_t kEdpConfigurationSet = 0x10a;
inline constexpr uint32_t kMstmCtrl = 0x111;
inline constexpr uint32_t kLinkRateSet = 0x115;
inline constexpr uint32_t kSinkCount = 0x200;
inline constexpr uint32_t kDeviceServiceIrqVector = 0x201;
inline constexpr uint32_t kLaneStatus = 0x202;
inline constexpr uint32_t kSinkStatus = 0x205;
inline constexpr uint32_t kSourceOui = 0x300;
inline constexpr uint32_t kSetPower = 0x600;
inline constexpr uint32_t kEdpRevision = 0x700;
inline constexpr uint32_t kExtendedCapabilities = 0x2200;
inline constexpr uint32_t kFeatureEnumeration = 0x2210;
inline constexpr uint32_t kProtocolConverterControl0 = 0x3050;

// SET_POWER's states.
inline constexpr uint8_t kPowerD0 = 1;
inline constexpr uint8_t kPowerD3 = 2;
// DOWNSPREAD_CTRL's 0.5% spread, which amdgpu tells every DisplayPort sink of.
inline constexpr uint8_t kSpreadAmp = 0x10;
// And its ignoring of the MSA's timing, which variable refresh needs.
inline constexpr uint8_t kMsaTimingIgnore = 0x80;
// MAIN_LINK_CHANNEL_CODING_SET's 8b/10b, LANE_COUNT_SET's enhanced framing, and
// TRAINING_PATTERN_SET's scrambling off.
inline constexpr uint8_t kCoding8b10b = 1;
inline constexpr uint8_t kEnhancedFraming = 0x80;
inline constexpr uint8_t kScramblingDisable = 0x20;
// PROTOCOL_CONVERTER_CONTROL_0's HDMI rather than DVI out of an adaptor.
inline constexpr uint8_t kHdmiOutput = 0x01;
// DPRX_FEATURE_ENUMERATION_LIST's VSC SDP extension for colorimetry, which BT.2020 is sent with.
inline constexpr uint8_t kVscColorimetry = 0x08;
} // namespace dpcd

// A link's rate (LINK_BW_SET) and lane count.
struct Link {
  uint8_t rate = 0;
  uint8_t lanes = 0;

  bool operator==(const Link &) const = default;

  // How many bytes a second the link carries, in kB: each lane a byte a symbol.
  uint64_t kilobytesPerSecond() const { return uint64_t{rate} * kLinkRateUnitKhz * lanes; }

  // Whether the link carries `timing` at `bitsPerPixel`.
  bool carries(const display::Timing &timing, unsigned bitsPerPixel = 24) const {
    return uint64_t{timing.pixelClockKhz} * bitsPerPixel <= kilobytesPerSecond() * 8;
  }

  // As "4 lanes at HBR2".
  std::string describe() const {
    const char *name = (rate == kRbr)    ? "RBR"
                       : (rate == kHbr)  ? "HBR"
                       : (rate == kHbr2) ? "HBR2"
                       : (rate == kHbr3) ? "HBR3"
                                         : nullptr;
    char text[48];
    if (name) {
      snprintf(text, sizeof(text), "%u lane%s at %s", lanes, (lanes == 1) ? "" : "s", name);
    } else {
      snprintf(text, sizeof(text), "%u lane%s at %02x", lanes, (lanes == 1) ? "" : "s", rate);
    }
    return text;
  }
};

// Whether training takes `link`: one of the 8b/10b rates over 1, 2 or 4 lanes.
inline bool trainable(const Link &link) {
  return ((link.rate == kRbr) || (link.rate == kHbr) || (link.rate == kHbr2) ||
          (link.rate == kHbr3)) &&
         ((link.lanes == 1) || (link.lanes == 2) || (link.lanes == 4));
}

// The next rate and lane count down, or the same at the bottom.
inline uint8_t slowerRate(uint8_t rate) {
  return (rate > kHbr2) ? kHbr2 : (rate > kHbr) ? kHbr : kRbr;
}
inline uint8_t fewerLanes(uint8_t lanes) { return (lanes > 2) ? 2 : 1; }

// The receiver capability field, 000h to 00Fh, with DisplayPort 1.3's extended field at 2200h in
// its place where 00Eh says there is one, as retrieve_link_cap reads them: a DisplayPort 1.3 sink
// says HBR2 in the first, for older sources, and its fastest rate in the second.
struct Capabilities {
  static constexpr size_t kSize = 16;

  std::array<uint8_t, kSize> bytes{};

  uint8_t revision() const { return bytes[0]; }
  // The fastest link the sink takes.
  Link max() const { return {bytes[1], static_cast<uint8_t>(bytes[2] & 0x1f)}; }
  bool enhancedFraming() const { return bytes[2] & 0x80; }
  bool tps3() const { return bytes[2] & 0x40; }
  bool tps4() const { return bytes[3] & 0x80; }
  bool downspread() const { return bytes[3] & 0x01; }
  // DP_MSA_TIMING_PAR_IGNORED: the sink can ignore the MSA's timing.
  bool ignoresMsaTiming() const { return bytes[7] & 0x40; }
  // A branch device, as an adaptor to HDMI, with a downstream port of `downstreamType`: 0
  // DisplayPort, 1 VGA, 2 DVI, HDMI or DP++, 3 another.
  bool branch() const { return bytes[5] & 0x01; }
  uint8_t downstreamType() const { return (bytes[5] >> 1) & 0x3; }
  // Whether its downstream ports' capabilities follow at 080h, four bytes each.
  bool detailedDownstream() const { return bytes[5] & 0x10; }
  // TRAINING_AUX_RD_INTERVAL, and whether the extended field is present.
  uint8_t trainingInterval() const { return bytes[0x0e] & 0x7f; }
  bool extended() const { return bytes[0x0e] & 0x80; }

  // The first field, then the extended one where the first says it follows and `extended` holds
  // one whose revision is at least the first's, as amdgpu takes it.
  static Capabilities from(std::span<const uint8_t> first, std::span<const uint8_t> extended = {}) {
    Capabilities capabilities;
    std::copy_n(first.begin(), std::min(first.size(), kSize), capabilities.bytes.begin());
    if (capabilities.extended() && (extended.size() >= kSize) && extended[0] &&
        (extended[0] >= capabilities.bytes[0])) {
      std::copy_n(extended.begin(), kSize, capabilities.bytes.begin());
    }
    return capabilities;
  }

  // As "DPCD 1.4, 4 lanes at HBR3, TPS3, TPS4, downspread".
  std::string describe() const {
    char text[128];
    snprintf(text, sizeof(text), "DPCD %x.%x, %s%s%s%s%s", revision() >> 4, revision() & 0xf,
             max().describe().c_str(), enhancedFraming() ? ", enhanced framing" : "",
             tps3() ? ", TPS3" : "", tps4() ? ", TPS4" : "", downspread() ? ", downspread" : "");
    return text;
  }
};

// Whether a branch device's first downstream port, by its four bytes at 080h, is DVI, HDMI or DP++.
inline bool downstreamTmds(std::span<const uint8_t> port) {
  constexpr uint8_t kTypeMask = 0x07;
  constexpr uint8_t kDvi = 2;
  constexpr uint8_t kHdmi = 3;
  constexpr uint8_t kDualMode = 5;
  auto type = port.empty() ? 0 : port[0] & kTypeMask;
  return (type == kDvi) || (type == kHdmi) || (type == kDualMode);
}

// Such a port's limit on the TMDS clock it sends, in kHz, from the same bytes, or zero where it
// says none; and whether it sends 10 bits a color (drm_dp_downstream_max_bpc).
inline uint32_t downstreamTmdsLimitKhz(std::span<const uint8_t> port) {
  return ((port.size() >= 2) && downstreamTmds(port)) ? port[1] * 2'500u : 0;
}
inline bool downstreamDeepColor(std::span<const uint8_t> port) {
  constexpr uint8_t kDepthMask = 0x03; // zero is 8 bits
  return (port.size() >= 3) && downstreamTmds(port) && (port[2] & kDepthMask);
}

// The fastest link both ends take: the sink's, no faster than the source's `rate`, at a rate and
// lane count training takes, as amdgpu reads a sink's that are not one. No lanes where there is
// none.
inline Link limit(const Link &sink, uint8_t rate) {
  auto fastest = std::min(sink.rate, rate);
  Link link;
  for (auto standard : {kRbr, kHbr, kHbr2, kHbr3}) {
    if (standard <= fastest) {
      link.rate = standard;
    }
  }
  link.lanes = (sink.lanes >= 4) ? 4 : (sink.lanes >= 2) ? 2 : (sink.lanes >= 1) ? 1 : 0;
  if (!link.rate) {
    link.lanes = 0;
  }
  return link;
}

// decide_dp_link_settings: the slowest link within `verified` that carries `timing` at
// `bitsPerPixel`, counting up lanes at each rate before the next rate. None if even `verified`
// does not.
inline std::optional<Link> leastCarrying(const Link &verified, const display::Timing &timing,
                                         unsigned bitsPerPixel = 24) {
  for (auto rate : {kRbr, kHbr, kHbr2, kHbr3}) {
    if (rate > verified.rate) {
      break;
    }
    for (uint8_t lanes : {1, 2, 4}) {
      if (lanes > verified.lanes) {
        break;
      }
      Link link{rate, lanes};
      if (link.carries(timing, bitsPerPixel)) {
        return link;
      }
    }
  }
  return std::nullopt;
}

// How a training attempt ended, as dp_perform_link_training reports it: clock recovery failed on
// the first lane, the second, or one of the last two; or after it, equalization failed with every
// lane's clock still recovered, the first lane's still recovered, or none; or the sink went away.
enum class Training {
  kSuccess,
  kClockLane0,
  kClockLane1,
  kClockLanes23,
  kEqualization,
  kEqualizationClockPartial,
  kEqualizationClock,
  kAborted,
};

inline const char *describe(Training result) {
  switch (result) {
  case Training::kSuccess:
    return "trained";
  case Training::kClockLane0:
    return "clock recovery failed on lane 0";
  case Training::kClockLane1:
    return "clock recovery failed on lane 1";
  case Training::kClockLanes23:
    return "clock recovery failed on lane 2 or 3";
  case Training::kEqualization:
    return "equalization failed";
  case Training::kEqualizationClockPartial:
    return "equalization lost some lanes' clock";
  case Training::kEqualizationClock:
    return "equalization lost the clock";
  case Training::kAborted:
    return "the sink went away";
  }
  return "unknown";
}

// decide_fallback_link_setting for 8b/10b: the link to try after `current` failed with `result`,
// within `max`, which a failed equalization lowers so a later failure cannot climb back. False at
// the slowest link, or when the sink went away.
inline bool fallBack(Link &max, Link &current, Training result) {
  switch (result) {
  case Training::kClockLane0:
  case Training::kClockLane1:
  case Training::kClockLanes23:
    if (current.rate > kRbr) {
      current.rate = slowerRate(current.rate);
    } else if (current.lanes > 1) {
      current.rate = max.rate;
      if (result == Training::kClockLane0) {
        return false;
      }
      current.lanes = (result == Training::kClockLane1)     ? 1
                      : (result == Training::kClockLanes23) ? 2
                                                            : fewerLanes(current.lanes);
    } else {
      return false;
    }
    return true;
  case Training::kEqualization:
  case Training::kEqualizationClockPartial:
    if (current.lanes > 1) {
      current.lanes = fewerLanes(current.lanes);
    } else if (current.rate > kRbr) {
      current.rate = slowerRate(current.rate);
      max.rate = current.rate;
      current.lanes = max.lanes;
    } else {
      return false;
    }
    return true;
  case Training::kEqualizationClock:
    if (current.rate > kRbr) {
      current.rate = slowerRate(current.rate);
      max.rate = current.rate;
      current.lanes = max.lanes;
      return true;
    }
    return false;
  case Training::kSuccess:
  case Training::kAborted:
    return false;
  }
  return false;
}

// The fastest link left of `fastest` once `failed`, the slowest within it that carries a mode, did
// not train with `result`: fewer lanes where some did not recover their clock, and otherwise a
// slower rate. No lanes where none is left. For a driver that trains only links that carry its
// mode, where fallBack tries every slower one.
inline Link without(Link fastest, const Link &failed, Training result) {
  if ((result == Training::kClockLanes23) || (result == Training::kClockLane1)) {
    fastest.lanes = std::min<uint8_t>(fastest.lanes, (result == Training::kClockLane1) ? 1 : 2);
  } else if (failed.rate > kRbr) {
    fastest.rate = slowerRate(failed.rate);
  } else if ((failed.lanes > 1) && (result != Training::kClockLane0)) {
    fastest = {kRbr, fewerLanes(failed.lanes)};
  } else {
    fastest = {};
  }
  return fastest;
}
} // namespace desktop::dp

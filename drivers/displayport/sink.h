/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   DisplayPort sinks over an AUX channel
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "dpcd.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <span>
#include <string>

// What a display driver reads of a DisplayPort sink over its AUX channel, as amdgpu's
// retrieve_link_cap and dp_read_hpd_rx_irq_data read it. An AUX channel here is a driver's own
// class, whose read(address, bytes) and write(address, bytes) say whether the sink took them.
namespace desktop::dp {

// SINK_COUNT's low six bits, and its seventh in the top bit.
constexpr unsigned sinkCount(uint8_t count) { return (count & 0x3fu) | ((count & 0x80u) >> 1); }

// A sink: its DPCD's capabilities; for a branch device, how many displays are behind it, its first
// port's limit on the TMDS clock it sends, or zero, and whether that port sends 10 bits a color;
// and whether it takes a VSC packet's word for how pixels are encoded, which it is sent BT.2020
// with.
struct Sink {
  Capabilities capabilities;
  unsigned sinkCount = 0;
  uint32_t tmdsLimitKhz = 0;
  bool portDeepColor = false;
  bool vscColorimetry = false;

  bool operator==(const Sink &other) const {
    return (capabilities.bytes == other.capabilities.bytes) && (sinkCount == other.sinkCount) &&
           (tmdsLimitKhz == other.tmdsLimitKhz) && (portDeepColor == other.portDeepColor) &&
           (vscColorimetry == other.vscColorimetry);
  }

  // Whether there is a display to read an EDID of: a branch device may have none behind it.
  bool displays() const { return !capabilities.branch() || sinkCount; }

  // Whether the display, whose EDID is `edid`, takes `timing` at `bits` a color, 8 or 10. Behind a
  // branch device's HDMI port, HDMI's rules say: deep color for 10, and a TMDS clock, a quarter
  // faster then, within what the port sends and the display takes. Every other display takes 8, and
  // 10 where its EDID gives that depth, but none does behind an analog port.
  bool takes(const display::Timing &timing, const display::Edid &edid, unsigned bits) const {
    constexpr uint8_t kDisplayPort = 0;
    constexpr uint8_t kHdmi = 2;
    auto port = capabilities.branch() ? capabilities.downstreamType() : kDisplayPort;
    if ((port != kHdmi) && !tmdsLimitKhz) {
      return (bits <= 8) || ((port == kDisplayPort) && (edid.color.bitsPerComponent >= bits));
    }
    auto clock = uint64_t{timing.pixelClockKhz} * bits / 8;
    auto within = [clock](uint32_t limitKhz) { return !limitKhz || (clock <= limitKhz); };
    return ((bits <= 8) || (portDeepColor && edid.deepColor30)) && within(tmdsLimitKhz) &&
           within(edid.maxTmdsKhz);
  }

  // As "DisplayPort (DPCD 1.2, 4 lanes at HBR2, enhanced framing), through a branch device to HDMI
  // up to 300 MHz".
  std::string describe() const {
    constexpr const char *kDownstream[] = {"DisplayPort", "VGA", "HDMI or DVI", "another"};
    auto text = "DisplayPort (" + capabilities.describe() + ")";
    if (capabilities.branch()) {
      text += ", through a branch device to ";
      text += kDownstream[capabilities.downstreamType()];
      if (tmdsLimitKhz) {
        text += " up to " + std::to_string(tmdsLimitKhz / 1000) + " MHz";
      }
    }
    return text;
  }
};

// The sink on `aux`, awake, or nothing where its capabilities do not read.
template <typename Aux> std::optional<Sink> readSink(Aux &aux) {
  uint8_t first[Capabilities::kSize] = {};
  if (!aux.read(dpcd::kReceiverCapabilities, first)) {
    return std::nullopt;
  }
  uint8_t extended[Capabilities::kSize] = {};
  auto saysExtended = (first[0x0e] & 0x80) != 0;
  auto hasExtended = saysExtended && aux.read(dpcd::kExtendedCapabilities, extended);
  Sink sink;
  sink.capabilities = Capabilities::from(first, hasExtended ? std::span<const uint8_t>(extended)
                                                            : std::span<const uint8_t>());
  // Its features are in the extended field too, which a sink without one leaves undefined.
  uint8_t features = 0;
  sink.vscColorimetry = saysExtended &&
                        aux.read(dpcd::kFeatureEnumeration, std::span(&features, 1)) &&
                        (features & dpcd::kVscColorimetry);
  uint8_t count = 0;
  if (aux.read(dpcd::kSinkCount, std::span(&count, 1))) {
    sink.sinkCount = sinkCount(count);
  }
  if (sink.capabilities.branch() && sink.capabilities.detailedDownstream()) {
    uint8_t port[4] = {};
    if (aux.read(dpcd::kDownstreamPort0, port)) {
      sink.tmdsLimitKhz = downstreamTmdsLimitKhz(port);
      sink.portDeepColor = downstreamDeepColor(port);
    }
  }
  return sink;
}

// What a sink's short pulse asks a look at: its displays, its service requests, and its lanes.
struct Pulse {
  unsigned sinkCount = 0;
  // SINK_COUNT, DEVICE_SERVICE_IRQ_VECTOR, and the lanes' status, 200h to 205h.
  uint8_t status[6] = {};
  // Whether the lanes' status says the link lost what training gave it.
  bool linkLost = false;

  std::string describe() const {
    char text[160];
    snprintf(text, sizeof(text),
             "sink count %u, service requests %02x, lane status %02x %02x, alignment %02x, sink "
             "%02x",
             sinkCount, status[1], status[2], status[3], status[4], status[5]);
    return text;
  }
};

// The pulse's cause, with the service requests acknowledged, or nothing where the sink does not
// answer.
template <typename Aux> std::optional<Pulse> readPulse(Aux &aux) {
  Pulse pulse;
  if (!aux.read(dpcd::kSinkCount, pulse.status)) {
    return std::nullopt;
  }
  const auto &status = pulse.status;
  if (status[1]) {
    (void)aux.write(dpcd::kDeviceServiceIrqVector, std::span<const uint8_t>(&status[1], 1));
  }
  pulse.sinkCount = sinkCount(status[0]);
  // dp_parse_link_loss_status over the lanes the sink was told of.
  uint8_t laneCount = 0;
  auto lanes = aux.read(dpcd::kLaneCountSet, std::span(&laneCount, 1))
                   ? std::min<unsigned>(laneCount & 0x1f, 4)
                   : 0;
  for (unsigned lane = 0; lane < lanes; ++lane) {
    auto bits = (status[2 + lane / 2] >> (4 * (lane % 2))) & 0x7;
    pulse.linkLost = pulse.linkLost || (bits != 0x7);
  }
  pulse.linkLost = pulse.linkLost || (lanes && !(status[4] & 0x01));
  return pulse;
}
} // namespace desktop::dp

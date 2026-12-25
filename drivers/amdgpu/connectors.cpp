/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU display connectors other than the panel
 *   Desktop Drivers
 **********************************************************/
#include "connectors.h"

#include "aux.h"
#include "dcn.h"
#include "ddc.h"

#include <base/log.h>
#include <cstdio>
#include <display/edid.h>
#include <unistd.h>

namespace desktop::amdgpu {
namespace {
// An EDID's blocks over DDC: the base block at offset 0 and its first extension at 128, which is
// all an offset reaches without the E-DDC segment pointer. A read that fails is tried once more,
// since a sink plugged in a moment ago may not answer yet.
constexpr uint8_t kEdidAddress = 0x50;
constexpr size_t kEdidBlock = 128;
constexpr useconds_t kEdidRetry = 100'000;

// The connect filter amdgpu's link encoder sets: an interrupt only once the pin has held for 8 of
// its periods.
constexpr uint32_t kToggleFilter = 0x00000008;

// wake_up_aux_channel: a sink whose AUX channel slept, after being told to go to D3, takes up to a
// millisecond to answer, so it is asked up to ten times.
constexpr unsigned kAuxWakeAttempts = 10;
constexpr useconds_t kAuxWakeRetry = 1'000;

std::vector<uint8_t> readEdid(DdcLine &ddc, DdcLine::Result &result) {
  std::vector<uint8_t> edid(kEdidBlock);
  result = ddc.read(kEdidAddress, 0, edid);
  if (result != DdcLine::Result::kOk) {
    usleep(kEdidRetry);
    result = ddc.read(kEdidAddress, 0, edid);
  }
  if (result != DdcLine::Result::kOk) {
    return {};
  }
  if (edid[126]) {
    edid.resize(2 * kEdidBlock);
    if (ddc.read(kEdidAddress, kEdidBlock, std::span(edid).subspan(kEdidBlock)) !=
        DdcLine::Result::kOk) {
      edid.resize(kEdidBlock);
    }
  }
  return edid;
}

// The same blocks over I2C on a DisplayPort display's AUX channel.
std::vector<uint8_t> readEdid(AuxChannel &aux) {
  std::vector<uint8_t> edid(kEdidBlock);
  auto ok = aux.readI2c(kEdidAddress, 0, edid);
  if (!ok) {
    usleep(kEdidRetry);
    ok = aux.readI2c(kEdidAddress, 0, edid);
  }
  if (!ok) {
    return {};
  }
  if (edid[126]) {
    edid.resize(2 * kEdidBlock);
    if (!aux.readI2c(kEdidAddress, kEdidBlock, std::span(edid).subspan(kEdidBlock))) {
      edid.resize(kEdidBlock);
    }
  }
  return edid;
}

// As "DisplayPort (DPCD 1.2, 4 lanes at HBR2, enhanced framing), through a branch device to HDMI
// up to 300 MHz".
std::string describeSink(const DisplayPortSink &sink) {
  static constexpr const char *kDownstream[] = {"DisplayPort", "VGA", "HDMI or DVI", "another"};
  auto text = "DisplayPort (" + sink.capabilities.describe() + ")";
  if (sink.capabilities.branch()) {
    text += ", through a branch device to ";
    text += kDownstream[sink.capabilities.downstreamType()];
    if (sink.tmdsLimitKhz) {
      text += " up to " + std::to_string(sink.tmdsLimitKhz / 1000) + " MHz";
    }
  }
  return text;
}

std::string summarize(std::span<const uint8_t> bytes) {
  auto edid = display::parseEdid(bytes);
  if (!edid) {
    return "an EDID that does not parse";
  }
  char text[256];
  auto written =
      snprintf(text, sizeof(text), "%s (%s), %ux%u mm",
               edid->name.empty() ? "a display" : edid->name.c_str(), edid->identity().c_str(),
               edid->widthMillimeters, edid->heightMillimeters);
  if (!edid->timings.empty() && (written > 0) && (static_cast<size_t>(written) < sizeof(text))) {
    const auto &preferred = edid->timings.front();
    auto refresh = preferred.refreshMillihertz();
    snprintf(text + written, sizeof(text) - written, ", preferring %ux%u at %u.%03u Hz",
             preferred.width, preferred.height, refresh / 1000, refresh % 1000);
  }
  return text;
}
} // namespace

Connectors::Connectors(const Mmio &mmio, std::span<const DisplayPath> paths,
                       std::optional<unsigned> panel)
    : mmio_(mmio) {
  unsigned displayPorts = 0;
  unsigned hdmis = 0;
  for (const auto &path : paths) {
    if (panel && (path.hpd == *panel)) {
      continue;
    }
    Connector connector;
    connector.path = path;
    connector.identifier = static_cast<uint32_t>(connectors_.size() + 1);
    char name[16];
    if (path.type() == DisplayPath::kHdmi) {
      snprintf(name, sizeof(name), "HDMI-A-%u", ++hdmis);
    } else if (path.type() == DisplayPath::kDisplayPort) {
      snprintf(name, sizeof(name), "DP-%u", ++displayPorts);
    } else {
      snprintf(name, sizeof(name), "Connector-%u", connector.identifier);
    }
    connector.name = name;

    // Hot plug detection on, as amdgpu's link encoder enables it, if firmware left it off.
    auto control = at(kHpdControl, path.hpd, kHpdStride);
    if (!(mmio_.read(control) & kHpdEnable)) {
      base::logInfo("%s's hot plug pin %u was off; switching it on.", connector.name.c_str(),
                    path.hpd + 1);
      mmio_.modify(control, 0, kHpdEnable);
    }
    mmio_.write(at(kHpdToggleFilter, path.hpd, kHpdStride), kToggleFilter);
    connector.hpdControl = mmio_.read(control);
    for (size_t index = 0; index < connector.auxState.size(); ++index) {
      connector.auxState[index] = mmio_.read(at(kAuxState[index], path.aux, kAuxStride));
    }
    initializeAux(connector);
    connectors_.push_back(std::move(connector));
  }
}

void Connectors::initializeAux(const Connector &connector) {
  if (connector.path.type() != DisplayPath::kDisplayPort) {
    return;
  }
  auto aux = connector.path.aux;
  for (size_t index = 0; index < connector.auxState.size(); ++index) {
    mmio_.write(at(kAuxState[index], aux, kAuxStride), connector.auxState[index]);
  }
  mmio_.modify(at(kAuxControl, aux, kAuxStride), kAuxHpdSelect | kAuxLsReadEnable,
               connector.path.hpd << kAuxHpdSelectShift);
  mmio_.modify(at(kAuxDphyRxControl0, aux, kAuxStride), kAuxRxReceiveWindow, 0);
}

std::optional<DisplayPortSink> Connectors::readSink(const Connector &connector,
                                                    std::vector<uint8_t> &edid, std::string &why) {
  AuxChannel aux(mmio_, connector.path.aux);
  auto failed = [&aux, &why](const char *what) {
    why = std::string(what) + ": " + AuxChannel::describe(aux.last());
    return std::nullopt;
  };

  // wake_up_aux_channel, then retrieve_link_cap's reads.
  uint8_t power = 0;
  auto awake = false;
  for (unsigned attempt = 0; (attempt < kAuxWakeAttempts) && !awake; ++attempt) {
    awake = aux.read(dp::dpcd::kSetPower, std::span(&power, 1)) && (power != dp::dpcd::kPowerD3);
    if (!awake) {
      usleep(kAuxWakeRetry);
    }
  }
  uint8_t first[dp::Capabilities::kSize] = {};
  if (!aux.read(dp::dpcd::kReceiverCapabilities, first)) {
    return failed("its DPCD did not answer");
  }
  uint8_t extended[dp::Capabilities::kSize] = {};
  auto saysExtended = (first[0x0e] & 0x80) != 0;
  auto hasExtended = saysExtended && aux.read(dp::dpcd::kExtendedCapabilities, extended);
  DisplayPortSink sink;
  // Its features are in the extended field too, which a sink without one leaves undefined.
  uint8_t features = 0;
  sink.vscColorimetry = saysExtended &&
                        aux.read(dp::dpcd::kFeatureEnumeration, std::span(&features, 1)) &&
                        (features & dp::dpcd::kVscColorimetry);
  sink.capabilities = dp::Capabilities::from(first, hasExtended ? std::span<const uint8_t>(extended)
                                                                : std::span<const uint8_t>());
  uint8_t count = 0;
  if (aux.read(dp::dpcd::kSinkCount, std::span(&count, 1))) {
    // SINK_COUNT's low six bits, and its seventh in the top bit.
    sink.sinkCount = (count & 0x3fu) | ((count & 0x80u) >> 1);
  }
  if (sink.capabilities.branch() && sink.capabilities.detailedDownstream()) {
    uint8_t port[4] = {};
    if (aux.read(dp::dpcd::kDownstreamPort0, port)) {
      sink.tmdsLimitKhz = dp::downstreamTmdsLimitKhz(port);
    }
  }

  // A branch device with nothing behind it has no EDID to give.
  if (!sink.capabilities.branch() || sink.sinkCount) {
    edid = readEdid(aux);
    if (edid.empty()) {
      why = std::string("its EDID could not be read: ") + AuxChannel::describe(aux.last());
    }
  }
  return sink;
}

bool Connectors::read(Connector &connector) {
  auto sense = mmio_.read(at(kHpdIntStatus, connector.path.hpd, kHpdStride)) & kHpdSense;
  if (!sense) {
    auto changed = connector.connected;
    if (changed) {
      base::logInfo("%s: the display was taken away.", connector.name.c_str());
      ++connector.changes;
    }
    connector.connected = false;
    connector.adaptor.reset();
    connector.sink.reset();
    connector.edid.clear();
    return changed;
  }

  DdcLine ddc(mmio_, connector.path.aux);
  std::optional<DualModeAdaptor> adaptor;
  if (connector.path.type() == DisplayPath::kDisplayPort) {
    uint8_t bytes[DualModeAdaptor::kSize] = {};
    if (ddc.read(DualModeAdaptor::kAddress, 0, bytes) == DdcLine::Result::kOk) {
      adaptor = DualModeAdaptor::parse(bytes);
    }
  }

  // A DisplayPort connector without an adaptor has a DisplayPort display, whose DPCD and EDID are
  // read over AUX.
  std::vector<uint8_t> edid;
  std::optional<DisplayPortSink> sink;
  auto result = DdcLine::Result::kOk;
  std::string why;
  if ((connector.path.type() != DisplayPath::kDisplayPort) || adaptor) {
    edid = readEdid(ddc, result);
    if (edid.empty()) {
      why = DdcLine::describe(result);
    }
  } else {
    initializeAux(connector);
    sink = readSink(connector, edid, why);
  }

  auto changed = !connector.connected || (adaptor != connector.adaptor) ||
                 (sink != connector.sink) || (edid != connector.edid);
  connector.connected = true;
  connector.adaptor = adaptor;
  connector.sink = sink;
  connector.edid = std::move(edid);
  if (!changed) {
    return false;
  }
  ++connector.changes;

  auto through = adaptor ? " through " + adaptor->describe()
                 : sink  ? " over " + describeSink(*sink)
                         : std::string();
  if (!connector.edid.empty()) {
    base::logInfo("%s: %s%s.", connector.name.c_str(), summarize(connector.edid).c_str(),
                  through.c_str());
  } else if (sink && sink->capabilities.branch() && !sink->sinkCount) {
    base::logInfo("%s: %s, with no display behind it.", connector.name.c_str(),
                  describeSink(*sink).c_str());
  } else if ((connector.path.type() == DisplayPath::kDisplayPort) && !adaptor && !sink) {
    base::logInfo("%s: something whose hot plug detect is high, but no dual-mode adaptor or "
                  "DisplayPort sink answered (%s).",
                  connector.name.c_str(), why.c_str());
  } else {
    base::logInfo("%s: a display whose EDID could not be read: %s%s.", connector.name.c_str(),
                  why.c_str(), through.c_str());
  }
  return true;
}

// Raised on the opposite of what the pin shows now. The interrupt follows the pin's level, so a
// change between reading it and arming still raises one. A DisplayPort display's short pulses
// raise one too.
void Connectors::arm(const Connector &connector) {
  mmio_.modify(at(kHpdIntControl, connector.path.hpd, kHpdStride),
               kHpdIntPolarity | kHpdRxIntEnable,
               kHpdIntEnable | (connector.connected ? 0 : kHpdIntPolarity) |
                   (connector.sink ? kHpdRxIntEnable : 0));
}

bool Connectors::detect() {
  auto changed = false;
  for (auto &connector : connectors_) {
    changed = read(connector) || changed;
    arm(connector);
  }
  return changed;
}

void Connectors::restore() {
  for (const auto &connector : connectors_) {
    mmio_.write(at(kHpdControl, connector.path.hpd, kHpdStride), connector.hpdControl);
    mmio_.write(at(kHpdToggleFilter, connector.path.hpd, kHpdStride), kToggleFilter);
    initializeAux(connector);
  }
}

std::optional<Connectors::FirstPipe> Connectors::litOnFirstPipe() const {
  for (const auto &connector : connectors_) {
    auto transmitter = connector.path.transmitter;
    if (!(mmio_.read(at(kDigBeEnCntl, transmitter, kDigStride)) & kDigEnable)) {
      continue;
    }
    auto frontEnds = (mmio_.read(at(kDigBeCntl, transmitter, kDigStride)) & kDigFeSourceSelect) >>
                     kDigFeSourceSelectShift;
    for (unsigned frontEnd = 0; frontEnds; ++frontEnd, frontEnds >>= 1) {
      if ((frontEnds & 1) &&
          ((mmio_.read(at(kDigFeCntl, frontEnd, kDigStride)) & kDigSourceSelect) == 0)) {
        return FirstPipe{connector.identifier, frontEnd};
      }
    }
  }
  return std::nullopt;
}

void Connectors::acknowledge(unsigned pin) {
  auto control = at(kHpdIntControl, pin, kHpdStride);
  mmio_.modify(control, 0, kHpdIntAck);
  auto sense = mmio_.read(at(kHpdIntStatus, pin, kHpdStride)) & kHpdSense;
  mmio_.modify(control, kHpdIntPolarity, sense ? 0 : kHpdIntPolarity);
}

void Connectors::acknowledgeShortPulse(unsigned pin) {
  mmio_.modify(at(kHpdIntControl, pin, kHpdStride), 0, kHpdRxIntAck);
}

Connectors::ShortPulse Connectors::shortPulse(unsigned pin) {
  ShortPulse pulse;
  for (auto &connector : connectors_) {
    if ((connector.path.hpd != pin) || !connector.sink) {
      continue;
    }
    pulse.identifier = connector.identifier;
    // dp_read_hpd_rx_irq_data: SINK_COUNT, DEVICE_SERVICE_IRQ_VECTOR, and the lanes' status.
    AuxChannel aux(mmio_, connector.path.aux);
    uint8_t status[8] = {};
    if (!aux.read(dp::dpcd::kSinkCount, status)) {
      base::logInfo("%s: a short pulse, whose status could not be read (%s); reading it again.",
                    connector.name.c_str(), AuxChannel::describe(aux.last()));
      pulse.changed = read(connector);
      arm(connector);
      return pulse;
    }
    if (status[1]) {
      (void)aux.write(dp::dpcd::kDeviceServiceIrqVector, std::span<const uint8_t>(&status[1], 1));
    }
    auto count = (status[0] & 0x3fu) | ((status[0] & 0x80u) >> 1);
    base::logInfo("%s: a short pulse: sink count %u, service requests %02x, lane status %02x %02x, "
                  "alignment %02x, sink %02x.",
                  connector.name.c_str(), count, status[1], status[2], status[3], status[4],
                  status[5]);
    // A branch device whose displays came or went is read again, as amdgpu detects it again.
    if (connector.sink->capabilities.branch() && (count != connector.sink->sinkCount)) {
      pulse.changed = read(connector);
      arm(connector);
      return pulse;
    }
    // dp_parse_link_loss_status over the lanes the sink was told of.
    uint8_t laneCount = 0;
    auto lanes = aux.read(dp::dpcd::kLaneCountSet, std::span(&laneCount, 1))
                     ? static_cast<uint8_t>(laneCount & 0x1f)
                     : uint8_t{0};
    for (unsigned lane = 0; lane < lanes; ++lane) {
      auto bits = (status[2 + lane / 2] >> (4 * (lane % 2))) & 0x7;
      pulse.linkLost = pulse.linkLost || (bits != 0x7);
    }
    pulse.linkLost = pulse.linkLost || (lanes && !(status[4] & 0x01));
    return pulse;
  }
  return pulse;
}

bool Connectors::interrupted(unsigned pin) {
  for (auto &connector : connectors_) {
    if (connector.path.hpd == pin) {
      auto changed = read(connector);
      arm(connector);
      return changed;
    }
  }
  return false;
}
} // namespace desktop::amdgpu

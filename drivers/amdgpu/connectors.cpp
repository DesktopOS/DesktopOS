/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU display connectors other than the panel
 *   Desktop Drivers
 **********************************************************/
#include "connectors.h"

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
    connectors_.push_back(std::move(connector));
  }
}

bool Connectors::read(Connector &connector) {
  auto sense = mmio_.read(at(kHpdIntStatus, connector.path.hpd, kHpdStride)) & kHpdSense;
  if (!sense) {
    auto changed = connector.connected;
    if (changed) {
      base::logInfo("%s: the display was taken away.", connector.name.c_str());
    }
    connector.connected = false;
    connector.adaptor.reset();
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

  // A DisplayPort connector without an adaptor has a DisplayPort display, whose EDID is read over
  // AUX, which this driver does not do for any but the panel.
  std::vector<uint8_t> edid;
  auto result = DdcLine::Result::kOk;
  if ((connector.path.type() != DisplayPath::kDisplayPort) || adaptor) {
    edid = readEdid(ddc, result);
  }

  auto changed = !connector.connected || (adaptor != connector.adaptor) || (edid != connector.edid);
  connector.connected = true;
  connector.adaptor = adaptor;
  connector.edid = std::move(edid);
  if (!changed) {
    return false;
  }

  auto through = adaptor ? " through " + adaptor->describe() : std::string();
  if (!connector.edid.empty()) {
    base::logInfo("%s: %s%s.", connector.name.c_str(), summarize(connector.edid).c_str(),
                  through.c_str());
  } else if ((connector.path.type() == DisplayPath::kDisplayPort) && !adaptor) {
    base::logInfo("%s: a DisplayPort display, whose EDID is not read yet.", connector.name.c_str());
  } else {
    base::logInfo("%s: a display whose EDID could not be read: %s%s.", connector.name.c_str(),
                  DdcLine::describe(result), through.c_str());
  }
  return true;
}

// Raised on the opposite of what the pin shows now. The interrupt follows the pin's level, so a
// change between reading it and arming still raises one.
void Connectors::arm(const Connector &connector) {
  mmio_.modify(at(kHpdIntControl, connector.path.hpd, kHpdStride), kHpdIntPolarity,
               kHpdIntEnable | (connector.connected ? 0 : kHpdIntPolarity));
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

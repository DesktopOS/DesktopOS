/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU display connectors other than the panel
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "dpcd.h"
#include "dualmode.h"
#include "registers.h"
#include "vbios.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace desktop::amdgpu {

// A DisplayPort display, or the branch device in front of one, as its DPCD describes it over the
// connector's AUX channel: its receiver capabilities, how many displays a branch device has
// behind it, the TMDS clock a branch device's HDMI or DVI port is limited to, if it says, and
// whether it takes a VSC packet's word for how pixels are encoded, which it is sent BT.2020 with.
struct DisplayPortSink {
  dp::Capabilities capabilities;
  unsigned sinkCount = 0;
  uint32_t tmdsLimitKhz = 0;
  bool vscColorimetry = false;

  bool operator==(const DisplayPortSink &other) const {
    return (capabilities.bytes == other.capabilities.bytes) && (sinkCount == other.sinkCount) &&
           (tmdsLimitKhz == other.tmdsLimitKhz) && (vscColorimetry == other.vscColorimetry);
  }
};

// One display connector other than the panel's, and what is plugged into it.
struct Connector {
  DisplayPath path;
  // Its output's identifier: 1 for the first after the panel's, in the video BIOS's order.
  uint32_t identifier = 0;
  // As Linux names it: by type, counted from 1, as "DP-1".
  std::string name;

  // Whether the hot plug pin says something is connected, the adaptor the connector goes through,
  // if any, a DisplayPort display's DPCD, and the connected display's EDID, if it could be read.
  // A DisplayPort connector has a DisplayPort display where no dual-mode adaptor answers on its
  // DDC line and a sink answers on its AUX channel.
  bool connected = false;
  std::optional<DualModeAdaptor> adaptor;
  std::optional<DisplayPortSink> sink;
  std::vector<uint8_t> edid;

  // Moves on each time what is connected changes, so what was learned of a display by training its
  // link can be kept until then.
  uint32_t changes = 0;

  // Whether its display is sent TMDS, as an HDMI connector's and an adaptor's are.
  bool tmds() const { return (path.type() == DisplayPath::kHdmi) || adaptor.has_value(); }

  // The fastest link the connector and its DisplayPort display both take, before training says
  // otherwise. Nothing without such a display.
  std::optional<dp::Link> maxLink() const {
    if (!sink) {
      return std::nullopt;
    }
    return dp::limit(sink->capabilities.max(), path.maxLinkRate());
  }

  // The pin's settings as firmware left them, which waking loses, and for a DisplayPort connector
  // its AUX channel's PHY settings (kAuxState), which nothing here works out and which the panel's
  // are written back for too.
  uint32_t hpdControl = 0;
  std::array<uint32_t, 2> auxState{};
};

// The display connectors besides the panel's, from the video BIOS: each one's hot plug pin read
// and its interrupt armed for the next change, and what is plugged in identified through its DDC
// line, or a DisplayPort display through its AUX channel. Nothing here lights them. See The other
// connectors in the README.
class Connectors {
public:
  // The paths other than `panel`'s pin, in order, with their pins enabled as amdgpu enables them.
  Connectors(const Mmio &mmio, std::span<const DisplayPath> paths, std::optional<unsigned> panel);

  std::span<const Connector> all() const { return connectors_; }

  // Reads every connector and arms each pin's interrupt for its next change. True if anything
  // changed. Holds the thread while it reads EDIDs, about 30 ms a display.
  bool detect();

  // After waking or a reset, which lose the pins' and AUX channels' settings: each put back. A pin
  // reads as
  // connected only once it has been high for its connection timer since it was enabled, and a
  // display that stayed plugged in raises no interrupt, so the caller waits kSettle before
  // detect.
  void restore();

  // How long a pin takes to read what is connected after restore: its connection timer, a few
  // milliseconds (amdgpu's older display code sets 2.5), with a wide margin.
  static constexpr std::chrono::milliseconds kSettle{50};

  // The hot plug interrupt for pin `pin`, from 0, as the interrupt arrives: acknowledged, and armed
  // for the opposite of what the pin shows now, so its level does not raise it again at once.
  void acknowledge(unsigned pin);

  // Then, outside the interrupt's handling: the pin's connector read again and armed. True if
  // anything changed.
  bool interrupted(unsigned pin);

  // A DisplayPort sink's short pulse on pin `pin`, from 0, as the interrupt arrives: acknowledged.
  void acknowledgeShortPulse(unsigned pin);

  // Then, outside the interrupt's handling, as amdgpu's dc_link_handle_hpd_rx_irq reads it: the
  // sink's link and service status, its service requests acknowledged, and the connector read
  // again where a branch device's count of displays behind it changed. What the pulse said.
  struct ShortPulse {
    // The connector, by identifier, or 0 if the pin is none of theirs.
    uint32_t identifier = 0;
    // What is connected changed, as interrupted() reports.
    bool changed = false;
    // The lanes' status says the link lost what training gave it.
    bool linkLost = false;
  };
  ShortPulse shortPulse(unsigned pin);

  // The connector, by its identifier, whose display firmware lit on the first timing generator,
  // and the front end feeding it: its UNIPHY's DIG enabled and fed by a front end on that
  // generator, as when a laptop starts with its lid closed and firmware lights a monitor rather
  // than the panel. None if firmware lit none of these.
  struct FirstPipe {
    uint32_t identifier = 0;
    unsigned frontEnd = 0;
  };
  std::optional<FirstPipe> litOnFirstPipe() const;

private:
  bool read(Connector &connector);
  void arm(const Connector &connector);
  // dcn10_aux_initialize: the connector's AUX channel follows its hot plug pin, with the widest
  // receive window.
  void initializeAux(const Connector &connector);
  // A DisplayPort display's DPCD and EDID over the connector's AUX channel, the EDID left empty
  // where it could not be read or a branch device has no display behind it. Nothing if no sink
  // answers, with `why` saying what failed.
  std::optional<DisplayPortSink> readSink(const Connector &connector, std::vector<uint8_t> &edid,
                                          std::string &why);

  const Mmio &mmio_;
  std::vector<Connector> connectors_;
};
} // namespace desktop::amdgpu

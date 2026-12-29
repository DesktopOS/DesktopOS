/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Monitors on Intel Type-C ports
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "../displayport/sink.h"
#include "aux.h"
#include "cdclk.h"
#include "ddi.h"
#include "phy.h"
#include "plan.h"
#include "registers.h"
#include "typec.h"

#include <base/async.h>
#include <base/executor.h>
#include <cstdint>
#include <display/edid.h>
#include <optional>
#include <string>
#include <vector>

namespace desktop::intel_gpu {

// A USB-C port and the DisplayPort display plugged into it: what it is, and its link. The engine
// around it gives it its power wells and the pipe that feeds it (Engine).
class Monitor {
public:
  // What is plugged in: the sink, its EDID, empty where it has none, and the fastest link that both
  // ends and the cable take, which training may find to be slower than they say.
  struct Found {
    dp::Sink sink;
    std::vector<uint8_t> edid;
    dp::Link fastest;

    bool operator==(const Found &) const = default;
  };

  // `typeC` counts the ports from TC1. `name` is its connector's, as "DP-1".
  Monitor(base::Executor &executor, const Mmio &mmio, unsigned typeC, unsigned pipe,
          std::string name);
  Monitor(const Monitor &) = delete;
  Monitor &operator=(const Monitor &) = delete;

  const std::string &name() const { return name_; }
  TypeCPort &port() { return port_; }
  AuxChannel &aux() { return aux_; }
  Ddi &ddi() { return ddi_; }
  const std::optional<Found> &found() const { return found_; }

  // Reads what is plugged into the port, which the display owns, and logs it where it is something
  // else than before. True if it is. The AUX channel holds the thread for about 30 ms a display.
  base::Async<bool> identify();
  // Nothing is plugged in any more. True if something was.
  bool gone();

  // A mode of what is plugged in, the slowest refresh of its variable one, in thousandths of a
  // hertz, or zero where it has only its own, and whether it is offered in HDR.
  struct Mode {
    display::Timing timing;
    uint32_t minimumMillihertz = 0;
    bool hdr = false;
  };
  // The modes of what is plugged in that the driver shows, the preferred one first: those its link
  // carries at 8 bits a color, up to `fastestPixelClockKhz`.
  std::vector<Mode> modes(uint32_t fastestPixelClockKhz) const;
  // `timing` over the slowest link that carries it, at 10 bits a color where the display takes them
  // and some link carries them, and otherwise at 8; or nothing where no link carries that, or with
  // `hdr` the display does not take HDR10.
  std::optional<Plan> plan(const display::Timing &timing, bool hdr) const;

  // The link started and trained for `plan`, from the port's PHY to the sink. Where it does not
  // train, the others that carry the mode are tried, at 8 bits a color once none is left that
  // carries more, and `plan` takes the one that does. False, after logging it, if none does. What
  // was learned of the link is kept in `found`, so `modes` no longer offers what it cannot carry.
  base::Async<bool> startLink(Plan &plan);
  // The sink asleep where it is still there, and the link and its PHY off. Always true.
  base::Async<bool> stopLink();
  // A link firmware left on, off, whichever pipe fed it.
  void abandonLink();

  // A sink's short pulse, read and acknowledged: whether its link is to be trained again, or what
  // is behind it is to be read again.
  struct Attention {
    bool retrain = false;
    bool identify = false;
  };
  Attention attention();

private:
  // `plan`'s link the slowest left that carries its mode at its depth, or where none does, its
  // depth 8 bits a color and the slowest that carries that. False if none does.
  bool chooseLink(Plan &plan) const;

  base::Executor &executor_;
  std::string name_;
  TypeCPort port_;
  AuxChannel aux_;
  C20Phy phy_;
  Ddi ddi_;
  std::optional<Found> found_;
};
} // namespace desktop::intel_gpu

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel Type-C ports
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "registers.h"

#include <base/async.h>
#include <base/executor.h>
#include <cstdint>

namespace desktop::intel_gpu {

// A USB-C port's PHY, which the display shares with USB: the Type-C subsystem (TCSS) gives it to
// the display while a display is plugged in through DisplayPort's alternate mode, as Linux's
// intel_tc.c takes it on display 30. The PICA's power well must be on, and DC states off, for all
// but `live`.
class TypeCPort {
public:
  // `index` counts the ports from the display's first, TC1.
  TypeCPort(base::Executor &executor, const Mmio &mmio, unsigned index)
      : executor_(executor), mmio_(mmio), index_(index), port_(reg::kTypeCPorts[index]) {}

  const reg::Port &port() const { return port_; }

  // Whether a display is there in alternate mode now.
  bool live() const;

  // The PHY's power on and its ownership taken, where a display is there. False if none is or the
  // subsystem did not give it.
  base::Async<bool> connect();
  // And given back. Always true.
  base::Async<bool> disconnect();
  bool connected() const { return lanes_ != 0; }

  // How many of the link's lanes the cable gives the display, from its pin assignment: four, or two
  // beside USB. Zero while not connected.
  uint8_t lanes() const { return lanes_; }

  // Whether the display owns the PHY, as firmware may have left it.
  bool owned() const;

private:
  // The subsystem told of a power request in advance, then the request.
  base::Async<bool> requestPower(bool on);
  base::Async<bool> awaitPower(bool on);

  base::Executor &executor_;
  const Mmio &mmio_;
  unsigned index_;
  const reg::Port &port_;
  uint8_t lanes_ = 0;
};
} // namespace desktop::intel_gpu

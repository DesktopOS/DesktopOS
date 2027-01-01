/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   PCI hosts that firmware leaves to the system
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <base/async.h>
#include <base/channel.h>
#include <cstddef>
#include <cstdint>
#include <device.rpc.h>

namespace desktop::pcibus {
// The ports of a PCI host that firmware has not started, whose registers are not all PCI's own.
// PciBus has none for any other host.
class HostPorts {
public:
  virtual ~HostPorts() = default;

  // Turns the host on and brings up each port the devicetree has a device behind. Nothing of the
  // host may be read before, its configuration space included. False, having said why, if the host
  // cannot be used. A port that does not come up is left out.
  virtual base::Async<bool> start(rpc::DeviceManager::Client &manager) = 0;

  // How many of the host's register windows are its own, configuration space among them. Its memory
  // windows follow.
  virtual size_t ownWindows() const = 0;

  // The bus behind the port that is device `device` of the root bus, as the devicetree numbers
  // them, or zero if it has no port that is up.
  virtual uint8_t busBehind(unsigned device) const = 0;

  // Has the port a function is behind say which stream its accesses are, without which the IOMMU
  // refuses them. False if the devicetree does not give the function one.
  virtual bool identify(uint16_t requester) = 0;

  // The devicetree's node for a function, or an invalid channel if it has none.
  virtual base::Async<base::Channel> nodeOf(uint16_t requester) = 0;
};
} // namespace desktop::pcibus

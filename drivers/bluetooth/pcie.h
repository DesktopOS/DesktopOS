/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Controllers on PCIe
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <base/async.h>
#include <base/device.h>
#include <base/interrupt.h>
#include <base/pageset.h>
#include <base/vmar.h>
#include <cstddef>
#include <cstdint>
#include <device.capnp.h>
#include <device.rpc.h>
#include <functional>
#include <pci/pci.h>
#include <string>
#include <vector>

namespace desktop::bluetooth {
// What the driver does with a controller it reaches over PCIe, which is not ready for HCI until it
// is started, and which it may have to start again.
class PcieLink {
public:
  virtual ~PcieLink() = default;

  // Resets the controller and starts it. False if it did not get there. An Intel controller is then
  // in its bootloader, ready for the loader (intel.h), and a Broadcom one ready for HCI.
  virtual base::Async<bool> start() = 0;

  // Whether operational firmware runs and nothing has gone wrong since, so that bringing the
  // controller up again needs no start().
  virtual bool running() const = 0;

  // The machine is about to suspend, to idle or else to RAM. Packets wait until wake. False if the
  // controller did not answer.
  virtual base::Async<bool> sleep(bool idle) = 0;

  // The machine woke. False if only start() brings the controller back.
  virtual base::Async<bool> wake() = 0;

  // Called when the controller has a fault it does not recover from by itself. Only start() brings
  // it back.
  virtual void setFaulted(std::function<void(const char *)> faulted) = 0;
};

// A controller's PCI function: its configuration and register windows mapped, and its one message
// interrupt.
class PcieFunction {
public:
  // Takes what bind was given, and maps the windows `windows` has a bit for, besides the one an
  // MSI-X table is in. `table` is false for a function that is to send MSI alone. False, having
  // said why, if any of it cannot be had.
  base::Async<bool> claim(const std::string &name, base::Pageset configuration, size_t offset,
                          size_t size, base::Device access, rpc::DeviceManager::Client &manager,
                          unsigned windows, bool table = true);

  // Programs the message interrupt, which claim does too, and a reset clears.
  bool programInterrupt(const std::string &name);

  volatile uint8_t *configuration() const { return configuration_; }
  volatile uint8_t *window(unsigned bar) const { return bars_[bar]; }
  size_t windowSize(unsigned bar) const { return sizes_[bar]; }
  bool usesMsix() const { return pci_.usesMsix(); }
  const base::DeviceRef &access() const { return access_; }
  const base::InterruptRef &interrupt() const { return interrupt_; }

private:
  base::Device access_;
  base::Pageset configurationPages_;
  base::Vmar configurationMapping_;
  volatile uint8_t *configuration_ = nullptr;
  pci::Function pci_;
  std::vector<base::Pageset> regions_;
  std::vector<base::Vmar> regionMappings_;
  volatile uint8_t *bars_[6] = {};
  size_t sizes_[6] = {};
  base::Interrupt interrupt_;
  uint64_t messageAddress_ = 0;
  uint32_t messageData_ = 0;
};
} // namespace desktop::bluetooth

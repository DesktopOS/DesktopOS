/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A Mac's PHY as the devicetree describes it
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "../registers/registers.h"
#include "phy.h"

#include <base/async.h>
#include <base/executor.h>
#include <device.rpc.h>
#include <devicetree.rpc.h>
#include <optional>

namespace desktop::apple_phy {
// The registers of a PHY, without those of a controller behind it.
class MappedRegisters : public Registers {
public:
  // Maps the PHY the device's `phys` names, whose every window is the device's too, and reads what
  // the machine's firmware calibrated it to. Nothing if either is missing, which goes to the log as
  // `name`'s.
  base::Async<std::optional<Calibration>> describe(base::Executor &executor,
                                                   rpc::DevicetreeNode::Client &node,
                                                   rpc::DeviceManager::Client &manager,
                                                   const char *name);

  uint32_t read(Window window, uint32_t at) override { return *pointer(window, at); }
  void write(Window window, uint32_t at, uint32_t value) override { *pointer(window, at) = value; }
  void pause(uint32_t microseconds) override;

protected:
  virtual volatile uint32_t *pointer(Window window, uint32_t at) const {
    return at32(windows_[static_cast<size_t>(window) % kPhyWindows], at);
  }

  static volatile uint32_t *at32(const drivers::Registers &registers, uint32_t at) {
    return reinterpret_cast<volatile uint32_t *>(registers.base() + at);
  }

private:
  drivers::Registers windows_[kPhyWindows];
};
} // namespace desktop::apple_phy

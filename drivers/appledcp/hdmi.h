/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A Mac's HDMI port
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "../applephy/mapped.h"
#include "../registers/registers.h"
#include "engine.h"
#include "port.h"
#include "screen.h"
#include "services.h"

#include <base/async.h>
#include <base/device.h>
#include <base/event.h>
#include <base/executor.h>
#include <base/rpc/client.h>
#include <cstdint>
#include <device.rpc.h>
#include <devicetree.rpc.h>
#include <functional>
#include <gpio.rpc.h>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace desktop::apple_dcp {
// The port, from the coprocessor that runs it to the pin that says something is plugged in. It is
// made once for a device and never destroyed. See drivers/README.md#a-macs-hdmi-port.
class HdmiPort {
public:
  // `node` and `manager` are the device's.
  HdmiPort(base::Executor &executor, std::string name, rpc::DevicetreeNode::Client &node,
           rpc::DeviceManager::Client &manager, base::Device device, std::unique_ptr<Engine> engine,
           Displays &displays);

  // Starts the coprocessor and the port, adds its output to the displays, and follows what is
  // plugged in for as long as the driver runs. One that cannot be used has no output.
  base::Task run();

private:
  struct Endpoint {
    std::unique_ptr<Services> services;
    std::vector<Services::Service> announced;
  };

  // The pin that is high while something is plugged in.
  struct Pin {
    std::unique_ptr<base::rpc::Client> transport;
    std::unique_ptr<rpc::Gpio::Client> gpio;
    uint16_t number = 0;
    bool activeLow = false;
    base::Event event;
  };

  base::Async<bool> start();
  base::Async<bool> startPhy();
  base::Async<bool> openPin();
  base::Async<bool> open(uint32_t number, Endpoint &endpoint);
  const Services::Service *find(const Endpoint &endpoint, const char *name) const;
  base::Async<std::optional<std::vector<uint8_t>>> use(Endpoint &endpoint, const char *name,
                                                       Request request);
  base::Task after(uint32_t milliseconds, std::function<void()> then);
  base::Async<bool> sleep(uint64_t microseconds);

  base::Async<bool> plugged();
  base::Async<bool> plug();
  base::Async<bool> display();
  base::Async<bool> show();
  base::Async<bool> follow();

  // The PHY as the coprocessor has it set up.
  class PhyLanes final : public Lanes {
  public:
    bool setRate(uint32_t rate) override;
    std::unique_ptr<apple_phy::Phy> phy;
  };

  class MappedCrossbar final : public CrossbarRegisters {
  public:
    explicit MappedCrossbar(apple_phy::MappedRegisters &clock) : clock_(clock) {}
    uint32_t read(uint32_t at) override { return *pointer(at); }
    void write(uint32_t at, uint32_t value) override { *pointer(at) = value; }
    void pause(uint32_t microseconds) override { clock_.pause(microseconds); }
    drivers::Registers registers;

  private:
    volatile uint32_t *pointer(uint32_t at) const {
      return reinterpret_cast<volatile uint32_t *>(registers.base() + at);
    }
    apple_phy::MappedRegisters &clock_;
  };

  base::Executor &executor_;
  const std::string name_;
  rpc::DevicetreeNode::Client &node_;
  rpc::DeviceManager::Client &manager_;
  base::Device device_;
  std::unique_ptr<Engine> engine_;
  Displays &displays_;
  Screen screen_;

  apple_phy::MappedRegisters phyRegisters_;
  MappedCrossbar crossbar_{phyRegisters_};
  PhyLanes lanes_;
  Link link_{lanes_};
  uint32_t phyNumber_ = 0;
  Pin pin_;

  // What the coprocessor was given for its services.
  std::vector<Memory> memory_;
  Endpoint system_;
  Endpoint display_;
  Endpoint starting_;
  Endpoint port_;
};
} // namespace desktop::apple_dcp

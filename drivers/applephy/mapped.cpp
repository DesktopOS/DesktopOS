/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A Mac's PHY as the devicetree describes it
 *   Desktop Drivers
 **********************************************************/
#include "mapped.h"

#include <base/log.h>
#include <base/rpc/client.h>
#include <base/system/time.h>
#include <utility>

namespace desktop::apple_phy {
base::Async<std::optional<Calibration>>
MappedRegisters::describe(base::Executor &executor, rpc::DevicetreeNode::Client &node,
                          rpc::DeviceManager::Client &manager, const char *name) {
  auto request = node.companionRequest();
  request.setProperty("phys");
  auto answer = co_await request.send();
  auto complete = answer.ok() && (answer.results().getRegions() == kPhyWindows);
  for (uint32_t i = 0; complete && (i < kPhyWindows); ++i) {
    windows_[i] = co_await drivers::window(manager, answer.results().getRegion() + i);
    complete = windows_[i].size() >= kPhyWindowSizes[i];
  }
  if (!complete) {
    base::logError("%s does not have the registers its PHY needs.", name);
    co_return std::nullopt;
  }

  base::rpc::Client transport(executor, answer.handles.node.take(),
                              rpc::DevicetreeNode::kInterfaceId);
  rpc::DevicetreeNode::Client phy(transport);
  transport.start();
  Calibration calibration;
  const struct {
    const char *property;
    Tunings &tunings;
    Window window;
  } wanted[] = {
      {"apple,tunable-axi2af", calibration.fabric, Window::kFabric},
      {"apple,tunable-common-a", calibration.common[0], Window::kCore},
      {"apple,tunable-common-b", calibration.common[1], Window::kCore},
      {"apple,tunable-lane0-usb", calibration.usbLane[0], Window::kCore},
      {"apple,tunable-lane1-usb", calibration.usbLane[1], Window::kCore},
      {"apple,tunable-lane0-dp", calibration.displayLane[0], Window::kCore},
      {"apple,tunable-lane1-dp", calibration.displayLane[1], Window::kCore},
  };
  for (const auto &each : wanted) {
    auto property = phy.propertyRequest();
    property.setName(each.property);
    auto value = co_await property.send();
    std::optional<Tunings> tunings;
    if (value.ok() && value.results().getPresent()) {
      auto bytes = value.results().getValue();
      tunings = parseTunings({bytes.begin(), bytes.size()},
                             windows_[static_cast<size_t>(each.window)].size());
    }
    if (!tunings) {
      base::logError("%s: the boot loader left no %s.", name, each.property);
      complete = false;
      break;
    }
    each.tunings = std::move(*tunings);
  }
  transport.stop();
  co_return complete ? std::optional(std::move(calibration)) : std::nullopt;
}

void MappedRegisters::pause(uint32_t microseconds) {
  uint64_t now = 0;
  (void)base::clockGet(Clock::kMonotonic, &now);
  for (auto end = now + uint64_t{microseconds} * 1000; now < end;) {
    (void)base::clockGet(Clock::kMonotonic, &now);
  }
}
} // namespace desktop::apple_phy

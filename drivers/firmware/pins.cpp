/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The pins a devicetree connects a device to
 *   Desktop Drivers
 **********************************************************/
#include "pins.h"

#include "firmware.h"

#include <base/log.h>
#include <base/rpc/client.h>
#include <gpio.rpc.h>
#include <optional>
#include <utility>

namespace desktop::drivers {
namespace {
// How long a controller's driver may take to start, in microseconds. For a driver from the boot
// archive that includes mounting the system volume, which the controllers' are on.
constexpr uint64_t kPatience = 30'000'000;

// Opens the controller and makes one call of it.
template <typename Call>
base::Async<SystemCallError> with(base::Executor &executor, const std::string &name,
                                  std::string controller, Call call) {
  auto channel = co_await openByFirmwareName(executor, "gpio", controller, kPatience);
  if (!channel.valid()) {
    base::logError("%s is wired to %s, which has no driver.", name.c_str(), controller.c_str());
    co_return SystemCallError::kNotReady;
  }
  base::rpc::Client transport(executor, std::move(channel), rpc::Gpio::kInterfaceId);
  rpc::Gpio::Client gpio(transport);
  transport.start();
  auto status = co_await call(gpio);
  transport.stop();
  co_return status;
}
} // namespace

base::Async<bool> selectPins(base::Executor &executor, std::string name,
                             rpc::DevicetreeNode::Client &node) {
  auto wanted = co_await node.pinsRequest().send();
  if (!wanted.ok()) {
    co_return false;
  }
  for (auto pin : wanted.results().getPins()) {
    auto status = co_await with(executor, name, pin.getController().cStr(),
                                [&](rpc::Gpio::Client &gpio) -> base::Async<SystemCallError> {
                                  auto request = gpio.selectRequest();
                                  request.setPin(pin.getPin());
                                  request.setFunction(pin.getFunction());
                                  co_return (co_await request.send()).status();
                                });
    if (status != SystemCallError::kSuccess) {
      base::logError("%s could not have pin %u: %ld.", name.c_str(), pin.getPin(),
                     static_cast<long>(status));
      co_return false;
    }
  }
  co_return true;
}

base::Async<SystemCallError> drivePin(base::Executor &executor, std::string name,
                                      rpc::DevicetreeNode::Client &node, const char *property,
                                      bool asserted) {
  auto request = node.pinRequest();
  request.setProperty(property);
  auto found = co_await request.send();
  if (!found.ok()) {
    co_return SystemCallError::kNotFound;
  }

  auto pin = found.results().getPin();
  auto status = co_await with(executor, name, pin.getController().cStr(),
                              [&](rpc::Gpio::Client &gpio) -> base::Async<SystemCallError> {
                                auto drive = gpio.driveRequest();
                                drive.setPin(pin.getPin());
                                drive.setHigh(asserted != pin.getActiveLow());
                                co_return (co_await drive.send()).status();
                              });
  if (status != SystemCallError::kSuccess) {
    base::logInfo("%s could not drive pin %u of %s: %ld.", name.c_str(), pin.getPin(),
                  pin.getController().cStr(), static_cast<long>(status));
  }
  co_return status;
}
} // namespace desktop::drivers

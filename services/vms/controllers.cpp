/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The computer's game controllers
 *   Desktop VM Manager
 **********************************************************/
#include "controllers.h"
#include <algorithm>
#include <base/log.h>
#include <base/registry.h>
#include <string_view>
#include <utility>

namespace desktop::vms::manager {
namespace {

// How the registry names the collections of a HID device's function (drivers/i2c.md#hid-devices),
// and so a controller: the generic desktop page's joystick and gamepad.
constexpr std::string_view kControllers[] = {"hid-collection:0001:0004",
                                             "hid-collection:0001:0005"};

// Whether a function is a controller. One without report IDs holds every collection of its device,
// and a controller whose device has a keyboard or a pointer there too is withheld as they are,
// which opening it tells (HidDevice.describe).
bool isController(::DeviceSummary::Reader device) {
  for (auto identifier : device.getIdentifiers()) {
    if (std::ranges::contains(kControllers, std::string_view(identifier.cStr()))) {
      return true;
    }
  }
  return false;
}
} // namespace

Controllers::Controllers(base::Executor &executor, std::function<void()> changed)
    : executor_(executor), changed_(std::move(changed)) {}

void Controllers::start() {
  if (!std::exchange(started_, true)) {
    executor_.spawn(watch());
  }
}

base::Async<base::Channel> Controllers::open(std::string name) {
  if (!transport_) {
    co_return base::Channel();
  }
  rpc::DeviceRegistry::Client registry(*transport_);
  auto request = registry.openRequest();
  request.setName(name.c_str());
  auto opened = co_await request.send();
  if (!opened.ok()) {
    base::logWarning("The game controller %s could not be opened (%d).", name.c_str(),
                     static_cast<int>(opened.status()));
    co_return base::Channel();
  }
  co_return opened.handles.device.take();
}

base::Task Controllers::watch() {
  auto service = co_await base::openService(executor_, "devices");
  if (!service.ok()) {
    base::logWarning("The device registry could not be opened (%d), so Linux has no game "
                     "controllers.",
                     static_cast<int>(service.status()));
    co_return;
  }
  transport_ = std::make_unique<base::rpc::Client>(executor_, service.handles.service.take(),
                                                   rpc::DeviceRegistry::kInterfaceId);
  transport_->start();
  rpc::DeviceRegistry::Client registry(*transport_);
  for (uint64_t generation = 0;;) {
    auto request = registry.watchRequest();
    request.setClass("hid");
    request.setGeneration(generation);
    auto seen = co_await request.send();
    if (!seen.ok()) {
      base::logWarning("Game controllers are no longer followed (%d).",
                       static_cast<int>(seen.status()));
      co_return;
    }
    generation = seen.results().getGeneration();

    auto describe = registry.describeRequest();
    describe.setClass("hid");
    auto described = co_await describe.send();
    std::vector<std::string> names;
    if (described.ok()) {
      for (auto device : described.results().getDevices()) {
        if (isController(device)) {
          names.emplace_back(device.getName().cStr());
        }
      }
    }
    if (names != names_) {
      names_ = std::move(names);
      changed_();
    }
  }
}
} // namespace desktop::vms::manager

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   HID over USB
 *   Desktop Drivers
 **********************************************************/
#include "../hid/functions.h"
#include "interface.h"

#include <algorithm>
#include <base/channel.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <cstdint>
#include <device.capnp.h>
#include <device.rpc.h>
#include <hid.capnp.h>
#include <hid.rpc.h>
#include <memory>
#include <optional>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <utility>
#include <vector>

// The USB transport for HID: each HID interface Xhci publishes is published again as a HidDevice
// for each of its functions, which the class driver for that function's collections binds and
// programs open by its `hid` name, as I2cHid does for HID over I2C. See drivers/i2c.md#hid-devices.
namespace desktop::usb_hid {
namespace {
struct Device : hid::Transport {
  explicit Device(base::Executor &executor) : interface(executor), functions(executor, *this) {}

  bool gone() const override { return !interface.online(); }

  base::Async<std::optional<std::vector<uint8_t>>> getFeature(uint8_t id) override {
    co_return co_await interface.getFeature(id);
  }

  base::Async<bool> setFeature(uint8_t id, std::vector<uint8_t> body) override {
    co_return co_await interface.setFeature(id, body);
  }

  base::Async<bool> setOutput(uint8_t id, std::vector<uint8_t> body, bool) override {
    co_return co_await interface.setOutput(id, body);
  }

  Interface interface;
  hid::Functions functions;

  std::unique_ptr<rpc::DeviceProvider::Server> providerServer;
  std::vector<base::Channel> held;
};

// What the interface says it is to firmware that reads no report descriptors.
::HidBoot bootOf(const Interface &interface) {
  constexpr uint8_t kSubclassBoot = 1;
  constexpr uint8_t kProtocolKeyboard = 1;
  constexpr uint8_t kProtocolMouse = 2;
  if (interface.subclass() != kSubclassBoot) {
    return ::HidBoot::NONE;
  }
  switch (interface.protocol()) {
  case kProtocolKeyboard:
    return ::HidBoot::KEYBOARD;
  case kProtocolMouse:
    return ::HidBoot::MOUSE;
  default:
    return ::HidBoot::NONE;
  }
}

// Reads the interrupt endpoint into the functions' queues until the device goes.
base::Task pump(Device &device) {
  while (device.interface.online()) {
    auto length = co_await device.interface.read();
    if (!device.interface.online()) {
      break;
    }
    if (!length) {
      continue;
    }
    device.functions.deliver(device.interface.data(), length, device.interface.arrived());
  }

  device.functions.left();
}
} // namespace

// The interface's own device. Opening it provides nothing, as with every bus; opening one of its
// functions' `hid` names reaches the function.
class InterfaceProvider : public rpc::DeviceProvider::Service {
public:
  explicit InterfaceProvider(Device &device) : device_(device) {}

  base::rpc::Handled connect(ConnectContext context) override {
    auto child = context.params().getChild();
    if (child) {
      if (!device_.functions.connect(child, context.paramHandles.client.take())) {
        context.fail(SystemCallError::kNotFound);
        co_return;
      }
      context.reply();
      co_return;
    }
    device_.held.emplace_back(context.paramHandles.client.take());
    context.reply();
    co_return;
  }

  base::rpc::Handled detach(DetachContext context) override {
    device_.interface.detach();
    device_.functions.left();
    context.reply();
    co_return;
  }

  // Nothing to do: Xhci holds the pending interrupt transfer across the suspend. Whether the
  // interface should wake the machine is its class driver's answer, which Xhci arms.
  base::rpc::Handled suspend(SuspendContext context) override {
    if (context.params().getQuiet().size() != 0) {
      context.results().setWake(::Wake::NEVER);
    } else if (context.params().getWakers().size() != 0) {
      context.results().setWake(::Wake::WAKE);
    }
    context.reply();
    co_return;
  }

  // The device is back as it was at power-on, so report protocol and the idle rate are set again.
  base::rpc::Handled resume(ResumeContext context) override {
    (void)co_await device_.interface.resume();
    context.reply();
    co_return;
  }

private:
  Device &device_;
};

class UsbHid : public rpc::DriverProvider::Service {
public:
  explicit UsbHid(base::Executor &executor) : executor_(executor) {}

  base::rpc::Handled bind(BindContext context) override {
    auto description = context.params().getDevice();
    std::string name = description.getName().cStr();
    auto told = std::make_unique<base::Channel>(context.paramHandles.manager.take());
    if (!told->valid()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto device = std::make_unique<Device>(executor_);
    if (!(co_await device->interface.open(name, context.paramHandles.transport.take()))) {
      device->interface.detach();
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    providers_.push_back(std::make_unique<InterfaceProvider>(*device));
    auto pair = base::Channel::create();
    device->providerServer = std::make_unique<rpc::DeviceProvider::Server>(
        executor_, std::move(pair.first), *providers_.back());
    device->providerServer->start();
    context.handles.provider = std::move(pair.second);
    context.reply();

    devices_.push_back(std::move(device));
    executor_.spawn(publish(*devices_.back(), description.getNode(), std::move(told)));
    co_return;
  }

private:
  // Reports `enumerated`, which every bus bind owes, then publishes the HID devices and starts
  // reading. Publishing waits for bind to have answered, since the manager is inside it.
  base::Task publish(Device &device, uint32_t node, std::unique_ptr<base::Channel> told) {
    base::rpc::Client transport(executor_, std::move(*told), rpc::DeviceManager::kInterfaceId);
    rpc::DeviceManager::Client manager(transport);
    transport.start();
    co_await manager.enumeratedRequest().send();

    const auto &interface = device.interface;
    hid::Identity identity;
    identity.vendor = interface.vendor();
    identity.product = interface.product();
    identity.version = interface.release();
    identity.name = interface.productName();
    identity.serial = interface.serial();
    identity.bus = ::HidBus::USB;
    identity.boot = bootOf(interface);
    device.functions.start(std::move(identity), interface.descriptor(), interface.reports());
    std::string collections;
    for (const auto &function : device.functions.functions()) {
      for (size_t i = 1; i < function.identifiers.size(); ++i) {
        collections += " " + function.identifiers[i].substr(15);
      }
    }
    base::logInfo("Took %s: HID over USB, %04x:%04x version %04x \"%s\", collections%s.",
                  interface.name().c_str(), interface.vendor(), interface.product(),
                  interface.release(), interface.productName().c_str(), collections.c_str());

    (void)co_await device.functions.publish(manager, node, interface.name() + "/hid");

    // Kept for as long as the device is, as I2cHid keeps its own.
    *told = transport.take();
    managers_.push_back(std::move(told));
    executor_.spawn(pump(device));
  }

  base::Executor &executor_;
  std::vector<std::unique_ptr<Device>> devices_;
  std::vector<std::unique_ptr<InterfaceProvider>> providers_;
  std::vector<std::unique_ptr<base::Channel>> managers_;
};

class Provider : public rpc::Provider::Service {
public:
  Provider(base::Executor &executor, UsbHid &driver) : executor_(executor), driver_(driver) {}

  base::rpc::Handled connect(ConnectContext context) override {
    auto server = std::make_unique<rpc::DriverProvider::Server>(
        executor_, context.paramHandles.client.take(), driver_);
    server->start();
    callers_.push_back(std::move(server));
    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  UsbHid &driver_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace desktop::usb_hid

int main(int, char *[], char *[]) {
  auto provider = desktop::base::providerChannel();
  if (!provider.isValid()) {
    desktop::base::logWarning("Not started as a service.");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("Could not create an executor.");
    return 1;
  }

  desktop::usb_hid::UsbHid driver(executor);
  desktop::usb_hid::Provider answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
  server.start();
  executor.run();
  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}

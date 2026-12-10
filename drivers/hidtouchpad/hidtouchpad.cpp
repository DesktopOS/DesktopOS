/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   HID touchpad driver
 *   Desktop Drivers
 **********************************************************/
#include "../hid/contactdevice.h"

#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/rpc/server.h>
#include <cstdint>
#include <device.capnp.h>
#include <device.rpc.h>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <touchpad.capnp.h>
#include <touchpad.rpc.h>
#include <vector>

// A Windows Precision Touchpad, from any HID transport: selects its contact-reporting input mode
// and turns its reports into frames of contacts for the compositor. See drivers/i2c.md.
namespace desktop::hid_touchpad {
namespace {
constexpr uint32_t kReadBatch = 64;
} // namespace

struct BoundDevice {
  BoundDevice(base::Executor &executor, std::string name, base::Channel channel)
      : contacts(executor, std::move(name), std::move(channel)) {}

  hid::ContactDevice contacts;
  std::unique_ptr<rpc::DeviceProvider::Server> providerServer;
  std::vector<std::unique_ptr<rpc::Touchpad::Server>> callers;
};

class TouchpadService : public rpc::Touchpad::Service {
public:
  explicit TouchpadService(hid::ContactDevice &device) : device_(device) {}

  base::rpc::Handled describe(DescribeContext context) override {
    const auto &surface = device_.layout.surface();
    context.results().setWidth(surface.width);
    context.results().setHeight(surface.height);
    context.results().setWidthMicrometers(surface.widthMicrometers);
    context.results().setHeightMicrometers(surface.heightMicrometers);
    context.results().setContacts(surface.contacts);
    context.results().setClickpad(surface.clickpad);
    context.reply();
    co_return;
  }

  base::rpc::Handled read(ReadContext context) override {
    auto wanted = context.params().getCount();
    if (wanted > kReadBatch) {
      wanted = kReadBatch;
    }

    while (wanted && device_.frames.empty()) {
      if (!device_.online) {
        context.fail(SystemCallError::kCanceled);
        co_return;
      }

      co_await device_.ready;
    }

    auto count = wanted < device_.frames.size() ? wanted : device_.frames.size();
    auto frames = context.results().initFrames(static_cast<unsigned>(count));
    for (unsigned i = 0; i < count; ++i) {
      const auto &frame = device_.frames.front();
      frames[i].setTime(frame.time);
      frames[i].setArrived(device_.arrivals.front());
      frames[i].setButton(frame.button);
      auto contacts = frames[i].initContacts(static_cast<unsigned>(frame.contacts.size()));
      for (unsigned j = 0; j < frame.contacts.size(); ++j) {
        const auto &contact = frame.contacts[j];
        contacts[j].setIdentifier(contact.identifier);
        contacts[j].setX(contact.x);
        contacts[j].setY(contact.y);
        contacts[j].setTouching(contact.touching);
        contacts[j].setFinger(contact.finger);
      }
      device_.pop();
    }

    context.reply();
    co_return;
  }

private:
  hid::ContactDevice &device_;
};

class TouchpadDeviceServer : public rpc::DeviceProvider::Service {
public:
  TouchpadDeviceServer(base::Executor &executor, BoundDevice &device)
      : executor_(executor), device_(device), service_(device.contacts) {}

  base::rpc::Handled connect(ConnectContext context) override {
    if (!device_.contacts.online) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }

    auto server = std::make_unique<rpc::Touchpad::Server>(
        executor_, context.paramHandles.client.take(), service_);
    server->start();
    device_.callers.push_back(std::move(server));
    context.reply();
    co_return;
  }

  base::rpc::Handled detach(DetachContext context) override {
    device_.contacts.online = false;
    device_.contacts.signal();
    context.reply();
    co_return;
  }

  // As a mouse, a touchpad must not wake the machine; see HidPointer.
  base::rpc::Handled suspend(SuspendContext context) override {
    context.results().setWake(::Wake::NEVER);
    context.reply();
    co_return;
  }

  // The device holds nothing this driver needs back but its modes; its HID transport was resumed
  // first.
  base::rpc::Handled resume(ResumeContext context) override {
    if (device_.contacts.online) {
      (void)co_await hid::selectModes(device_.contacts, hid::kInputModeTouchpad);
    }
    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  BoundDevice &device_;
  TouchpadService service_;
};

class HidTouchpad : public rpc::DriverProvider::Service {
public:
  explicit HidTouchpad(base::Executor &executor) : executor_(executor) {}

  base::rpc::Handled bind(BindContext context) override {
    auto description = context.params().getDevice();
    std::string name = description.getName().cStr();
    base::Channel manager = context.paramHandles.manager.take();

    if (!context.paramHandles.transport.valid()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto device =
        std::make_unique<BoundDevice>(executor_, name, context.paramHandles.transport.take());
    auto &contacts = device->contacts;
    if (!(co_await hid::describeContacts(contacts, hid::kUsageTouchPad))) {
      base::logDebug("Declining %s: no Precision Touchpad layout.", name.c_str());
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    (void)co_await hid::selectModes(contacts, hid::kInputModeTouchpad);

    contacts.online = true;
    executor_.spawn(hid::pumpContacts(contacts));

    auto pair = base::Channel::create();
    servers_.push_back(std::make_unique<TouchpadDeviceServer>(executor_, *device));
    device->providerServer = std::make_unique<rpc::DeviceProvider::Server>(
        executor_, std::move(pair.first), *servers_.back());
    device->providerServer->start();

    const auto &surface = contacts.layout.surface();
    base::logInfo("Took %s: touchpad, %ux%u over %u.%01ux%u.%01u mm, %u contacts%s.", name.c_str(),
                  surface.width, surface.height, surface.widthMicrometers / 1000,
                  (surface.widthMicrometers / 100) % 10, surface.heightMicrometers / 1000,
                  (surface.heightMicrometers / 100) % 10, surface.contacts,
                  surface.clickpad ? ", clickpad" : "");

    context.handles.provider = std::move(pair.second);
    devices_.push_back(std::move(device));
    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  std::vector<std::unique_ptr<BoundDevice>> devices_;
  std::vector<std::unique_ptr<TouchpadDeviceServer>> servers_;
};

class Provider : public rpc::Provider::Service {
public:
  Provider(base::Executor &executor, HidTouchpad &driver) : executor_(executor), driver_(driver) {}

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
  HidTouchpad &driver_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace desktop::hid_touchpad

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

  desktop::hid_touchpad::HidTouchpad driver(executor);
  desktop::hid_touchpad::Provider answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
  server.start();
  executor.run();
  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}

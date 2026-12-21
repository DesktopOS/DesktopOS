/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   HID pointer driver
 *   Desktop Drivers
 **********************************************************/
#include "../hid/pointer.h"
#include "../hid/wake.h"

#include <algorithm>
#include <base/channel.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/waiters.h>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <device.capnp.h>
#include <device.rpc.h>
#include <hid.capnp.h>
#include <hid.rpc.h>
#include <memory>
#include <pointer.capnp.h>
#include <pointer.rpc.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <utility>
#include <vector>

// A class driver for the mouse and pointer collections of HID devices any transport publishes:
// USB's, I2C's and Bluetooth's alike. See drivers/i2c.md#hid-devices.
namespace desktop::hid_pointer {
namespace {
constexpr size_t kBufferedEvents = 1024;
constexpr uint32_t kReadBatch = 64;
constexpr uint32_t kReportBatch = 64;

// The buttons Pointer names, as the button page numbers them from one: a mouse's side buttons are
// its fourth and fifth. The rest are dropped, as pointer.capnp asks.
constexpr ::Button kButtons[] = {::Button::LEFT, ::Button::RIGHT, ::Button::MIDDLE, ::Button::BACK,
                                 ::Button::FORWARD};
constexpr size_t kMaximumButtons = sizeof(kButtons) / sizeof(kButtons[0]);

struct BufferedEvent {
  ::Motion motion = ::Motion::NONE;
  int32_t x = 0;
  int32_t y = 0;
  ::Button button = ::Button::NONE;
  ::ButtonAction action = ::ButtonAction::RELEASE;
  int32_t scrollVertical = 0;
  int32_t scrollHorizontal = 0;

  // When the report that brought it arrived; see pointer.capnp.
  uint64_t time = 0;

  bool motionOnly() const {
    return button == ::Button::NONE && scrollVertical == 0 && scrollHorizontal == 0;
  }
};

// One report's contents. A report rather than an event, for the reason pointer.capnp gives: a
// movement and a button press in the same report happened together, and splitting them would invent
// an order.
struct Report {
  ::Motion motion = ::Motion::NONE;
  int32_t x = 0;
  int32_t y = 0;
  int32_t scrollVertical = 0;
  int32_t scrollHorizontal = 0;

  ::Button button[kMaximumButtons] = {};
  ::ButtonAction action[kMaximumButtons] = {};
  size_t buttons = 0;

  bool empty() const {
    return motion == ::Motion::NONE && !buttons && !scrollVertical && !scrollHorizontal;
  }
};
} // namespace

struct BoundDevice {
  BoundDevice(base::Executor &executor, std::string name, base::Channel channel)
      : name(std::move(name)),
        transport(executor, std::move(channel), rpc::HidDevice::kInterfaceId), hid(transport),
        ready(executor) {
    transport.start();
  }

  std::string name;
  base::rpc::Client transport;
  rpc::HidDevice::Client hid;
  bool online = true;

  // Pointer.describe's identity and name: `hid:<vendor>:<product>`, followed by `/` and what the
  // device calls itself where its transport gives that, since devices of different kinds can share
  // a vendor and product, as QEMU's USB tablet and mouse do; and that name, or the vendor and
  // product where it gives none.
  std::string identity;
  std::string productName;

  hid::ReportMap reports;
  hid::PointerLayout layout;
  ::HidBoot boot = ::HidBoot::UNKNOWN;
  std::deque<BufferedEvent> events;

  // Reads waiting for an event, woken when one is queued and when the device goes.
  base::Waiters ready;

  // The absolute device's last position, and whether it has reported one. Kept across reports so a
  // report with no movement can be told from one that moved back.
  int32_t absoluteX = 0;
  int32_t absoluteY = 0;
  bool positioned = false;

  bool down[kMaximumButtons] = {};

  std::unique_ptr<rpc::DeviceProvider::Server> providerServer;
  std::vector<std::unique_ptr<rpc::Pointer::Server>> callers;
};

namespace {
void push(BoundDevice &device, const BufferedEvent &event) {
  // A reader only wants the current position, so an unread absolute position is replaced rather
  // than queued. Only absolute: a relative report is a distance, and dropping one would move the
  // pointer incorrectly.
  if (event.motion == ::Motion::ABSOLUTE && event.motionOnly() && !device.events.empty() &&
      device.events.back().motion == ::Motion::ABSOLUTE && device.events.back().motionOnly()) {
    device.events.back() = event;
    return;
  }

  if (device.events.size() == kBufferedEvents) {
    device.events.pop_front();
  }
  device.events.push_back(event);
}

// One report, unless several buttons changed; then the motion goes with the first, since it
// happened once.
void flush(BoundDevice &device, const Report &report, uint64_t time) {
  if (report.empty()) {
    return;
  }

  for (size_t emitted = 0; emitted == 0 || emitted < report.buttons; ++emitted) {
    BufferedEvent event;
    if (emitted == 0) {
      event.motion = report.motion;
      event.x = report.x;
      event.y = report.y;
      event.scrollVertical = report.scrollVertical;
      event.scrollHorizontal = report.scrollHorizontal;
    }
    if (emitted < report.buttons) {
      event.button = report.button[emitted];
      event.action = report.action[emitted];
    }
    event.time = time;
    push(device, event);
  }
  device.ready.notify();
}

// Converts one HID report into this interface's report.
void accept(BoundDevice &device, const hid::PointerReport &decoded, uint64_t time) {
  Report report;
  if (device.layout.absolute()) {
    if (!device.positioned || (decoded.x != device.absoluteX) || (decoded.y != device.absoluteY)) {
      report.motion = ::Motion::ABSOLUTE;
      report.x = decoded.x;
      report.y = decoded.y;
      device.absoluteX = decoded.x;
      device.absoluteY = decoded.y;
      device.positioned = true;
    }
  } else if (decoded.x || decoded.y) {
    report.motion = ::Motion::RELATIVE;
    report.x = decoded.x;
    report.y = decoded.y;
  }
  report.scrollVertical = decoded.wheel;
  report.scrollHorizontal = decoded.pan;

  for (size_t i = 0; i < kMaximumButtons; ++i) {
    auto down = (decoded.buttons & (1u << i)) != 0;
    if (down == device.down[i]) {
      continue;
    }
    device.down[i] = down;
    report.button[report.buttons] = kButtons[i];
    report.action[report.buttons] = down ? ::ButtonAction::PRESS : ::ButtonAction::RELEASE;
    ++report.buttons;
  }

  flush(device, report, time);
}

// Releases every button held down, for a reader that will hear nothing more about them: a reader
// that saw a press must see its release, or the button stays down indefinitely.
void releaseHeld(BoundDevice &device, uint64_t time) {
  Report report;
  for (size_t i = 0; i < kMaximumButtons; ++i) {
    if (device.down[i]) {
      device.down[i] = false;
      report.button[report.buttons] = kButtons[i];
      report.action[report.buttons] = ::ButtonAction::RELEASE;
      ++report.buttons;
    }
  }
  flush(device, report, time);
}

// Reads reports from the transport until it goes away.
base::Task pump(BoundDevice &device) {
  auto identified = device.reports.identified();
  uint64_t last = 0;
  while (device.online) {
    auto request = device.hid.readRequest();
    request.setCount(kReportBatch);
    auto received = co_await request.send();
    if (!received.ok()) {
      if (received.status() != SystemCallError::kCanceled) {
        base::logWarning("Reading %s stopped with %ld.", device.name.c_str(),
                         static_cast<long>(received.status()));
      }
      break;
    }

    for (auto report : received.results().getReports()) {
      auto data = report.getData();
      const auto *body = data.begin();
      auto length = data.size();
      uint8_t id = 0;
      if (identified) {
        if (!length) {
          continue;
        }
        id = body[0];
        ++body;
        --length;
      }

      hid::PointerReport decoded;
      if (device.layout.decode(id, body, length, decoded)) {
        last = report.getTime();
        accept(device, decoded, last);
      }
    }
  }

  device.online = false;
  releaseHeld(device, last);
  device.ready.notify();
}
} // namespace

class PointerService : public rpc::Pointer::Service {
public:
  explicit PointerService(BoundDevice &device) : device_(device) {}

  base::rpc::Handled describe(DescribeContext context) override {
    const auto &layout = device_.layout;
    context.results().setKind(layout.absolute() ? ::PointerKind::TABLET : ::PointerKind::MOUSE);
    context.results().setIdentity(device_.identity.c_str());
    context.results().setName(device_.productName.c_str());
    context.results().setWidth(layout.width());
    context.results().setHeight(layout.height());
    context.results().setWheel(layout.hasWheel() || layout.hasPan());
    context.reply();
    co_return;
  }

  base::rpc::Handled read(ReadContext context) override {
    auto wanted = std::min(context.params().getCount(), kReadBatch);
    if (!wanted) {
      context.results().initEvents(0);
      context.reply();
      co_return;
    }

    while (device_.events.empty()) {
      if (!device_.online) {
        context.fail(SystemCallError::kCanceled);
        co_return;
      }
      co_await device_.ready;
    }

    auto count = std::min<size_t>(wanted, device_.events.size());
    auto events = context.results().initEvents(static_cast<unsigned>(count));
    for (size_t i = 0; i < count; ++i) {
      const auto &event = device_.events.front();
      events[i].setMotion(event.motion);
      events[i].setX(event.x);
      events[i].setY(event.y);
      events[i].setButton(event.button);
      events[i].setAction(event.action);
      events[i].setScrollVertical(event.scrollVertical);
      events[i].setScrollHorizontal(event.scrollHorizontal);
      events[i].setTime(event.time);
      device_.events.pop_front();
    }
    context.reply();
    co_return;
  }

private:
  BoundDevice &device_;
};

class PointerDeviceServer : public rpc::DeviceProvider::Service {
public:
  PointerDeviceServer(base::Executor &executor, BoundDevice &device)
      : executor_(executor), device_(device), service_(device) {}

  base::rpc::Handled connect(ConnectContext context) override {
    if (!device_.online) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    auto server = std::make_unique<rpc::Pointer::Server>(
        executor_, context.paramHandles.client.take(), service_);
    server->start();
    device_.callers.push_back(std::move(server));
    context.reply();
    co_return;
  }

  // A button held as the machine sleeps is released, since the device's power-on state after
  // waking is every button up, and it reports nothing until one changes.
  // A pointer must not wake the machine: a device signals a wakeup for any report, so it would
  // for a mouse being moved, not only clicked. One its device's keys move has no say, so the
  // keyboard decides; keys move a pointer by steps, never to a place.
  base::rpc::Handled suspend(SuspendContext context) override {
    releaseHeld(device_, 0);
    context.results().setWake(hid::keysMovePointer(device_.boot) && !device_.layout.absolute()
                                  ? ::Wake::INDIFFERENT
                                  : ::Wake::NEVER);
    context.reply();
    co_return;
  }

  // The transport brought the device back before this, as the manager resumes a bus first.
  base::rpc::Handled resume(ResumeContext context) override {
    context.reply();
    co_return;
  }

  base::rpc::Handled detach(DetachContext context) override {
    device_.online = false;
    device_.transport.stop();
    device_.ready.notify();
    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  BoundDevice &device_;
  PointerService service_;
};

class HidPointer : public rpc::DriverProvider::Service {
public:
  explicit HidPointer(base::Executor &executor) : executor_(executor) {}

  base::rpc::Handled bind(BindContext context) override {
    std::string name = context.params().getDevice().getName().cStr();
    auto channel = context.paramHandles.transport.take();
    if (!channel.valid()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto device = std::make_unique<BoundDevice>(executor_, name, std::move(channel));
    auto described = co_await device->hid.describeRequest().send();
    if (!described.ok()) {
      device->transport.stop();
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto descriptor = described.results().getReportDescriptor();
    if (!device->reports.parse(descriptor.begin(), descriptor.size()) ||
        !device->layout.describe(device->reports)) {
      device->transport.stop();
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    // An absolute device whose axes describe no range cannot be scaled to a screen, so it is
    // declined rather than guessed.
    if (device->layout.absolute() && (!device->layout.width() || !device->layout.height())) {
      device->transport.stop();
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    executor_.spawn(pump(*device));
    servers_.push_back(std::make_unique<PointerDeviceServer>(executor_, *device));
    auto pair = base::Channel::create();
    device->providerServer = std::make_unique<rpc::DeviceProvider::Server>(
        executor_, std::move(pair.first), *servers_.back());
    device->providerServer->start();

    device->boot = described.results().getBoot();
    auto vendor = described.results().getVendor();
    auto product = described.results().getProduct();
    char identity[16];
    snprintf(identity, sizeof(identity), "hid:%04x:%04x", vendor, product);
    device->identity = identity;
    device->productName = described.results().getName().cStr();
    if (!device->productName.empty()) {
      device->identity += "/" + device->productName;
    } else {
      device->productName =
          (device->layout.absolute() ? "Tablet " : "Mouse ") + device->identity.substr(4);
    }
    if (device->layout.absolute()) {
      base::logInfo("Took %s: HID pointer %04x:%04x \"%s\", absolute in %ux%u.", name.c_str(),
                    vendor, product, device->productName.c_str(), device->layout.width(),
                    device->layout.height());
    } else {
      base::logInfo("Took %s: HID pointer %04x:%04x \"%s\", relative.", name.c_str(), vendor,
                    product, device->productName.c_str());
    }
    context.handles.provider = std::move(pair.second);
    devices_.push_back(std::move(device));
    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  std::vector<std::unique_ptr<BoundDevice>> devices_;
  std::vector<std::unique_ptr<PointerDeviceServer>> servers_;
};

class Provider : public rpc::Provider::Service {
public:
  Provider(base::Executor &executor, HidPointer &driver) : executor_(executor), driver_(driver) {}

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
  HidPointer &driver_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace desktop::hid_pointer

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

  desktop::hid_pointer::HidPointer driver(executor);
  desktop::hid_pointer::Provider answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
  server.start();
  executor.run();
  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   HID touchpad driver
 *   Desktop Drivers
 **********************************************************/
#include "../hid/report.h"
#include "../hid/touchpad.h"

#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/system/time.h>
#include <cstdint>
#include <deque>
#include <device.capnp.h>
#include <device.rpc.h>
#include <hid.capnp.h>
#include <hid.rpc.h>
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
constexpr size_t kBufferedFrames = 512;
constexpr uint32_t kReadBatch = 64;
constexpr uint32_t kReportBatch = 64;

uint64_t now() {
  uint64_t seconds = 0;
  uint64_t nanoseconds = 0;
  (void)base::clockGet(kSystemCallClockMonotonic, &seconds, &nanoseconds);
  return seconds * 1000000 + nanoseconds / 1000;
}
} // namespace

struct BoundDevice {
  BoundDevice(base::Executor &executor, std::string name, base::Channel channel)
      : name(std::move(name)),
        transport(executor, std::move(channel), rpc::HidDevice::kInterfaceId),
        hid(this->transport) {
    this->transport.start();
    auto signal = base::Channel::create();
    readyRead = std::move(signal.first);
    readyWrite = std::move(signal.second);
  }

  std::string name;
  base::rpc::Client transport;
  rpc::HidDevice::Client hid;

  hid::ReportMap reports;
  hid::TouchpadLayout layout;
  bool online = false;

  std::deque<hid::TouchpadFrame> frames;
  base::Channel readyRead;
  base::Channel readyWrite;

  std::unique_ptr<rpc::DeviceProvider::Server> providerServer;
  std::vector<std::unique_ptr<rpc::Touchpad::Server>> callers;

  void signal() { (void)base::channelWrite(readyWrite.handle(), nullptr, 0, nullptr, 0); }
};

namespace {
// Reads reports from the transport until it goes away, gathering them into frames.
base::Task pump(BoundDevice &device) {
  hid::TouchpadFrames assembler(device.layout.scanTimeUnit());
  auto identified = device.reports.identified();

  while (device.online) {
    auto request = device.hid.readRequest();
    request.setCount(kReportBatch);
    auto received = co_await request.send();
    if (!received.ok()) {
      base::logWarning("Reading %s stopped with %ld.", device.name.c_str(),
                       static_cast<long>(received.status()));
      break;
    }

    auto arrived = now();
    auto before = device.frames.size();
    for (auto bytes : received.results().getReports()) {
      const auto *body = bytes.begin();
      auto length = bytes.size();
      if (identified) {
        if (!length || (body[0] != device.layout.reportId())) {
          continue;
        }
        ++body;
        --length;
      }

      hid::TouchpadReport report;
      if (!device.layout.decode(body, length, report)) {
        continue;
      }

      auto frame = assembler.add(report, arrived);
      if (!frame) {
        continue;
      }

      if (device.frames.size() == kBufferedFrames) {
        device.frames.pop_front();
      }
      device.frames.push_back(std::move(*frame));
    }

    if (device.frames.size() != before) {
      device.signal();
    }
  }

  device.online = false;
  device.signal();
}
} // namespace

class TouchpadService : public rpc::Touchpad::Service {
public:
  TouchpadService(base::Executor &executor, BoundDevice &device)
      : executor_(executor), device_(device) {}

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

      auto status = co_await base::Awaitable(executor_, device_.readyRead.handle());
      if (status != SystemCallError::kSuccess) {
        context.fail(status);
        co_return;
      }
      drainSignal();
    }

    // Consume the signal for frames already present when this call began.
    drainSignal();

    auto count = wanted < device_.frames.size() ? wanted : device_.frames.size();
    auto frames = context.results().initFrames(static_cast<unsigned>(count));
    for (unsigned i = 0; i < count; ++i) {
      const auto &frame = device_.frames.front();
      frames[i].setTime(frame.time);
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
      device_.frames.pop_front();
    }

    context.reply();
    co_return;
  }

private:
  void drainSignal() {
    for (;;) {
      size_t bytes = 0;
      size_t handles = 0;
      if (base::channelRead(device_.readyRead.handle(), nullptr, &bytes, nullptr, &handles) !=
          SystemCallError::kSuccess) {
        return;
      }
    }
  }

  base::Executor &executor_;
  BoundDevice &device_;
};

// Without this a Precision Touchpad reports through its mouse collection, as relative motion. It
// forgets with its power, so it is asked again after waking from suspend.
base::Async<bool> selectInputMode(BoundDevice &device) {
  auto mode = device.layout.inputModeReport();
  if (!mode) {
    co_return true;
  }

  auto body = device.layout.inputModeBody();
  auto request = device.hid.setFeatureRequest();
  request.setReportId(*mode);
  request.setReport(capnp::Data::Reader(body.data(), body.size()));
  auto answer = co_await request.send();
  if (!answer.ok()) {
    base::logError("%s did not accept the touchpad input mode.", device.name.c_str());
  }
  co_return answer.ok();
}

class TouchpadDeviceServer : public rpc::DeviceProvider::Service {
public:
  TouchpadDeviceServer(base::Executor &executor, BoundDevice &device)
      : executor_(executor), device_(device), service_(executor, device) {}

  base::rpc::Handled connect(ConnectContext context) override {
    if (!device_.online) {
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
    device_.online = false;
    device_.signal();
    context.reply();
    co_return;
  }

  // The device holds nothing this driver needs back but its input mode; its HID transport was
  // resumed first.
  base::rpc::Handled suspend(SuspendContext context) override {
    context.reply();
    co_return;
  }

  base::rpc::Handled resume(ResumeContext context) override {
    if (device_.online) {
      (void)co_await selectInputMode(device_);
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

    auto described = co_await device->hid.describeRequest().send();
    if (!described.ok()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto bytes = described.results().getReportDescriptor();
    if (!device->reports.parse(bytes.begin(), bytes.size()) ||
        !device->layout.describe(device->reports)) {
      base::logDebug("Declining %s: no Precision Touchpad layout.", name.c_str());
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    if (auto capabilities = device->layout.capabilitiesReport()) {
      auto request = device->hid.getFeatureRequest();
      request.setReportId(*capabilities);
      auto answer = co_await request.send();
      if (answer.ok()) {
        auto body = answer.results().getReport();
        device->layout.readCapabilities(body.begin(), body.size());
      }
    }

    (void)co_await selectInputMode(*device);

    device->online = true;
    executor_.spawn(pump(*device));

    auto pair = base::Channel::create();
    servers_.push_back(std::make_unique<TouchpadDeviceServer>(executor_, *device));
    device->providerServer = std::make_unique<rpc::DeviceProvider::Server>(
        executor_, std::move(pair.first), *servers_.back());
    device->providerServer->start();

    const auto &surface = device->layout.surface();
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

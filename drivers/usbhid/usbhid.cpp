/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   HID over USB
 *   Desktop Drivers
 **********************************************************/
#include "../hid/report.h"
#include "interface.h"

#include <algorithm>
#include <base/channel.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/waiters.h>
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
#include <utility>
#include <vector>

// The USB transport for HID: each HID interface Xhci publishes is published again as a HidDevice
// for each of its functions, which the class driver for that function's collections binds, as
// I2cHid does for HID over I2C. See drivers/i2c.md#hid-devices.
namespace desktop::usb_hid {
namespace {
// Reports held for a class driver that is not reading.
constexpr size_t kBufferedReports = 256;
constexpr uint32_t kReadBatch = 64;

struct Report {
  std::vector<uint8_t> data;
  uint64_t time = 0;
};

struct Device {
  explicit Device(base::Executor &executor) : interface(executor), ready(executor) {}

  Interface interface;

  // The functions the interface is published as, and the reports waiting for each.
  std::vector<hid::Function> functions;
  std::vector<std::deque<Report>> queued;

  // Reads waiting for a report, woken when one is queued and when the device goes.
  base::Waiters ready;

  std::unique_ptr<rpc::DeviceProvider::Server> providerServer;
  std::vector<base::Channel> held;
  std::vector<std::unique_ptr<rpc::HidDevice::Server>> hidServers;
};

// Reads the interrupt endpoint into the queue until the device goes.
base::Task pump(Device &device) {
  while (device.interface.online()) {
    auto length = co_await device.interface.read();
    if (!device.interface.online()) {
      break;
    }
    if (!length) {
      continue;
    }

    const auto *bytes = device.interface.data();
    auto function = hid::functionOf(device.functions, device.interface.reports(), bytes, length);
    if (function == device.functions.size()) {
      continue;
    }
    auto &queued = device.queued[function];
    if (queued.size() == kBufferedReports) {
      queued.pop_front();
    }
    queued.push_back({std::vector<uint8_t>(bytes, bytes + length), device.interface.arrived()});
    device.ready.notify();
  }

  device.ready.notify();
}
} // namespace

// One published function, as its class driver reaches it. Every function reads and writes any
// feature report, since a feature in one collection can govern another's input.
class HidService : public rpc::HidDevice::Service {
public:
  HidService(Device &device, size_t function) : device_(device), function_(function) {}

  base::rpc::Handled describe(DescribeContext context) override {
    const auto &interface = device_.interface;
    context.results().setVendor(interface.vendor());
    context.results().setProduct(interface.product());
    context.results().setVersion(interface.release());
    const auto &bytes = interface.descriptor();
    context.results().setReportDescriptor(capnp::Data::Reader(bytes.data(), bytes.size()));
    context.results().setName(interface.productName().c_str());
    context.reply();
    co_return;
  }

  base::rpc::Handled read(ReadContext context) override {
    auto wanted = std::min(context.params().getCount(), kReadBatch);
    auto &queued = device_.queued[function_];
    while (wanted && queued.empty()) {
      if (!device_.interface.online()) {
        context.fail(SystemCallError::kCanceled);
        co_return;
      }
      co_await device_.ready;
    }

    auto count = std::min<size_t>(wanted, queued.size());
    auto reports = context.results().initReports(static_cast<unsigned>(count));
    for (unsigned i = 0; i < count; ++i) {
      const auto &report = queued.front();
      reports[i].setData(capnp::Data::Reader(report.data.data(), report.data.size()));
      reports[i].setTime(report.time);
      queued.pop_front();
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled getFeature(GetFeatureContext context) override {
    auto report = co_await device_.interface.getFeature(context.params().getReportId());
    if (!report) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }
    context.results().setReport(capnp::Data::Reader(report->data(), report->size()));
    context.reply();
    co_return;
  }

  base::rpc::Handled setFeature(SetFeatureContext context) override {
    auto body = context.params().getReport();
    std::vector<uint8_t> bytes(body.begin(), body.end());
    if (!(co_await device_.interface.setFeature(context.params().getReportId(), bytes))) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled setOutput(SetOutputContext context) override {
    auto body = context.params().getReport();
    std::vector<uint8_t> bytes(body.begin(), body.end());
    if (!(co_await device_.interface.setOutput(context.params().getReportId(), bytes))) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }
    context.reply();
    co_return;
  }

private:
  Device &device_;
  size_t function_;
};

// The interface's own device. Opening it provides nothing, as with every bus: its HID devices are
// published as children.
class InterfaceProvider : public rpc::DeviceProvider::Service {
public:
  explicit InterfaceProvider(Device &device) : device_(device) {}

  base::rpc::Handled connect(ConnectContext context) override {
    device_.held.emplace_back(context.paramHandles.client.take());
    context.reply();
    co_return;
  }

  base::rpc::Handled detach(DetachContext context) override {
    device_.interface.detach();
    device_.ready.notify();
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
    device.functions =
        hid::deviceFunctions(interface.vendor(), interface.product(), interface.reports());
    device.queued.resize(device.functions.size());
    std::string collections;
    for (const auto &function : device.functions) {
      for (size_t i = 1; i < function.identifiers.size(); ++i) {
        collections += " " + function.identifiers[i].substr(15);
      }
    }
    base::logInfo("Took %s: HID over USB, %04x:%04x version %04x \"%s\", collections%s.",
                  interface.name().c_str(), interface.vendor(), interface.product(),
                  interface.release(), interface.productName().c_str(), collections.c_str());

    for (size_t index = 0; index < device.functions.size(); ++index) {
      const auto &function = device.functions[index];
      services_.push_back(std::make_unique<HidService>(device, index));
      auto pair = base::Channel::create();
      device.hidServers.push_back(std::make_unique<rpc::HidDevice::Server>(
          executor_, std::move(pair.first), *services_.back()));
      device.hidServers.back()->start();

      auto request = manager.publishRequest();
      request.setParent(node);
      auto childName = interface.name() + "/hid";
      if (!function.suffix.empty()) {
        childName += "/" + function.suffix;
      }
      request.setName(childName.c_str());
      const auto &identifiers = function.identifiers;
      auto names = request.initIdentifiers(static_cast<unsigned>(identifiers.size()));
      for (unsigned i = 0; i < identifiers.size(); ++i) {
        names.set(i, identifiers[i].c_str());
      }
      request.initRegisters(0);
      request.setInterruptNumber(0);
      request.setInterruptFlags(0);
      request.setMessageRequester(0xffffffffu);
      request.handles.transport = std::move(pair.second);

      auto response = co_await request.send();
      if (!response.ok()) {
        base::logError("Publishing %s failed with %ld.", childName.c_str(),
                       static_cast<long>(response.status()));
      }
    }

    // Kept for as long as the device is, as I2cHid keeps its own.
    *told = transport.take();
    managers_.push_back(std::move(told));
    executor_.spawn(pump(device));
  }

  base::Executor &executor_;
  std::vector<std::unique_ptr<Device>> devices_;
  std::vector<std::unique_ptr<InterfaceProvider>> providers_;
  std::vector<std::unique_ptr<HidService>> services_;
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

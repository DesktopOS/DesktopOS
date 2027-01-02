/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Apple I2C controller driver
 *   Desktop Drivers
 **********************************************************/
#include "../firmware/pins.h"

#include <algorithm>
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/interrupt.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/timer.h>
#include <base/vmar.h>
#include <base/waiters.h>
#include <chrono>
#include <cstdint>
#include <device.capnp.h>
#include <device.rpc.h>
#include <devicetree.capnp.h>
#include <devicetree.rpc.h>
#include <exception>
#include <gpio.capnp.h>
#include <i2c.capnp.h>
#include <i2c.rpc.h>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <vector>

// The I2C controllers of Apple's processors. Each device under one is published with a channel that
// transfers to its address alone. A controller has no power before the first transfer, so one
// whose devices no driver takes stays off.
//
// The registers are those of OpenBSD's apliic.c (ISC). The commands and bytes of a transfer go into
// a FIFO, and the controller sends them and says in its status how it went. See drivers/i2c.md.
namespace desktop::apple_i2c {
namespace {
using namespace std::chrono_literals;

constexpr size_t kPageSize = 0x1000;
constexpr size_t kRegistersSize = 0x2c;

// What to send: a byte, or how many bytes to read, with what comes before or after it.
constexpr size_t kSend = 0x00;
constexpr uint32_t kSendStart = 1u << 8;
constexpr uint32_t kSendStop = 1u << 9;
constexpr uint32_t kSendRead = 1u << 10;

constexpr size_t kReceive = 0x04;
constexpr uint32_t kReceiveEmpty = 1u << 8;

// How the last transfer went. Writing a bit clears it.
constexpr size_t kStatus = 0x14;
constexpr uint32_t kStatusRefused = 1u << 21;
constexpr uint32_t kStatusLostBus = 1u << 22;
constexpr uint32_t kStatusDeviceStuck = 1u << 23;
constexpr uint32_t kStatusJammed = 1u << 24;
constexpr uint32_t kStatusDone = 1u << 27;
constexpr uint32_t kStatusBusy = 1u << 28;

// Which of those raise the interrupt.
constexpr size_t kInterrupts = 0x18;

constexpr size_t kControl = 0x1c;
constexpr uint32_t kControlUnjam = 1u << 8;
constexpr uint32_t kControlClearSend = 1u << 9;
constexpr uint32_t kControlClearReceive = 1u << 10;
constexpr uint32_t kControlEnable = 1u << 11;

// From this revision on, a controller has to be enabled.
constexpr size_t kRevision = 0x28;
constexpr uint32_t kRevisionEnabled = 6;

// The bus runs at a sixteenth of the clock over the divider.
constexpr uint32_t kClockShare = 16;
constexpr uint32_t kDefaultHertz = 100000;
constexpr uint32_t kSmallestDivider = 4;
constexpr uint32_t kLargestDivider = 0xff;

// What fits in the FIFOs with the commands around it.
constexpr size_t kLongestWrite = 64;
constexpr uint32_t kLongestRead = 64;

constexpr uint16_t kLargestAddress = 0x7f;

// A device may hold the clock for 25 ms.
constexpr auto kPatience = 100ms;

// A property holding one number, or `otherwise`.
base::Async<uint32_t> number(rpc::DevicetreeNode::Client &node, const char *name,
                             uint32_t otherwise) {
  auto request = node.propertyRequest();
  request.setName(name);
  auto answer = co_await request.send();
  if (!answer.ok() || (answer.results().getValue().size() != sizeof(uint32_t))) {
    co_return otherwise;
  }
  uint32_t value = 0;
  for (auto byte : answer.results().getValue()) {
    value = (value << 8) | byte;
  }
  co_return value;
}
} // namespace

class Controller {
public:
  Controller(base::Executor &executor, std::string name, rpc::DevicetreeNode::Client &node)
      : executor_(executor), name_(std::move(name)), node_(node), lock_(executor),
        changed_(executor) {}

  const std::string &name() const { return name_; }
  base::Executor &executor() const { return executor_; }

  // Maps the registers without touching them, since they may have no power yet.
  bool map(size_t offset, size_t size, base::Pageset pages, base::Interrupt interrupt) {
    if (!pages.valid() || !interrupt.valid() || (size < kRegistersSize)) {
      return false;
    }
    auto extent = (offset + size + kPageSize - 1) & ~(kPageSize - 1);
    pages_ = std::move(pages);
    interrupt_ = std::move(interrupt);
    mapping_ = base::Vmar::reserve(kCurrentAddressSpace, extent);
    registers_ = reinterpret_cast<volatile uint8_t *>(
                     mapping_.map(pages_, extent, MemoryPermissions::kReadWrite,
                                  MemoryCache::kStrongUncacheable, 0, mapping_.start())) +
                 offset;
    return true;
  }

  // Writes to the device at `address` and then reads from it, with no stop between the two.
  base::Async<SystemCallError> transfer(uint16_t address, std::vector<uint8_t> write,
                                        uint32_t readCount, std::vector<uint8_t> &read) {
    if ((write.empty() && !readCount) || (write.size() > kLongestWrite) ||
        (readCount > kLongestRead)) {
      co_return SystemCallError::kInvalid;
    }
    auto held = co_await lock_.lock();
    if (!started_ && !co_await start()) {
      co_return SystemCallError::kNotReady;
    }

    at(kStatus) = ~0u;
    auto first = static_cast<uint32_t>(address) << 1;
    if (!write.empty()) {
      at(kSend) = kSendStart | first;
      for (size_t i = 0; i < write.size(); ++i) {
        auto last = (i + 1 == write.size()) && !readCount;
        at(kSend) = write[i] | (last ? kSendStop : 0);
      }
    }
    if (readCount) {
      at(kSend) = kSendStart | first | 1;
      at(kSend) = kSendRead | kSendStop | readCount;
    }

    auto status = co_await settle();
    if (status == SystemCallError::kSuccess) {
      for (uint32_t i = 0; i < readCount; ++i) {
        auto value = uint32_t{at(kReceive)};
        if (value & kReceiveEmpty) {
          base::logError("%s: the device at %02x sent %u bytes of %u.", name_.c_str(), address, i,
                         readCount);
          status = SystemCallError::kUnexpected;
          break;
        }
        read.push_back(static_cast<uint8_t>(value));
      }
    }
    if (status != SystemCallError::kSuccess) {
      read.clear();
      reset();
    }
    co_return status;
  }

private:
  volatile uint32_t &at(size_t offset) const {
    return *reinterpret_cast<volatile uint32_t *>(registers_ + offset);
  }

  base::Async<bool> start() {
    auto powered = co_await node_.powerOnRequest().send();
    if (!powered.ok()) {
      base::logError("%s has no power: %ld.", name_.c_str(), static_cast<long>(powered.status()));
      co_return false;
    }
    if (!co_await drivers::selectPins(executor_, name_, node_)) {
      co_return false;
    }
    auto clock = co_await node_.clockRequest().send();
    auto hertz = co_await number(node_, "clock-frequency", kDefaultHertz);
    if (!clock.ok() || !clock.results().getHertz() || !hertz) {
      base::logError("%s: the devicetree does not say how fast to run it.", name_.c_str());
      co_return false;
    }

    auto share = uint64_t{kClockShare} * hertz;
    divider_ = static_cast<uint32_t>(std::clamp<uint64_t>(
        (clock.results().getHertz() + share - 1) / share, kSmallestDivider, kLargestDivider));
    at(kInterrupts) = 0;
    reset();
    executor_.spawn(pump());
    started_ = true;
    base::logDebug("%s is revision %u, at %u kHz.", name_.c_str(), uint32_t{at(kRevision)},
                   clock.results().getHertz() / kClockShare / divider_ / 1000);
    co_return true;
  }

  // Empties both FIFOs, and lets go of a bus a device holds.
  void reset() {
    at(kControl) = divider_ | kControlUnjam | kControlClearSend | kControlClearReceive |
                   ((at(kRevision) >= kRevisionEnabled) ? kControlEnable : 0);
    at(kStatus) = ~0u;
  }

  // Waits until the transfer is over, and says how it went.
  base::Async<SystemCallError> settle() {
    auto over = [this] { return (at(kStatus) & (kStatusDone | kStatusRefused)) != 0; };
    auto expired = std::make_shared<bool>(false);
    executor_.spawn([](base::Executor &executor, base::Waiters &waiters,
                       std::shared_ptr<bool> expired) -> base::Task {
      auto timer = base::Timer::create();
      timer.setAfter(kPatience);
      (void)co_await base::Awaitable(executor, timer.handle());
      *expired = true;
      waiters.notify();
    }(executor_, changed_, expired));
    at(kInterrupts) = kStatusDone | kStatusRefused;
    while (!over() && !*expired) {
      co_await changed_;
    }
    at(kInterrupts) = 0;

    auto status = uint32_t{at(kStatus)};
    if (status & kStatusRefused) {
      co_return SystemCallError::kUnexpected;
    }
    if (!(status & kStatusDone) ||
        (status & (kStatusBusy | kStatusLostBus | kStatusDeviceStuck | kStatusJammed))) {
      base::logError("%s did not finish a transfer: %08x.", name_.c_str(), status);
      co_return SystemCallError::kTimedOut;
    }
    at(kStatus) = kStatusDone;
    co_return SystemCallError::kSuccess;
  }

  // The interrupt is turned off as it arrives, so that its line is not up once acknowledged.
  base::Task pump() {
    for (;;) {
      if (co_await base::Awaitable(executor_, interrupt_) != SystemCallError::kSuccess) {
        base::logError("Waiting for %s's interrupt failed.", name_.c_str());
        co_return;
      }
      at(kInterrupts) = 0;
      (void)uint32_t{at(kInterrupts)};
      (void)interrupt_.acknowledge();
      changed_.notify();
    }
  }

  base::Executor &executor_;
  std::string name_;
  rpc::DevicetreeNode::Client &node_;
  base::AsyncMutex lock_;
  base::Waiters changed_;
  base::Pageset pages_;
  base::Vmar mapping_;
  base::Interrupt interrupt_;
  volatile uint8_t *registers_ = nullptr;
  uint32_t divider_ = 0;
  bool started_ = false;
};

class I2cDevice : public rpc::I2cDevice::Service {
public:
  I2cDevice(Controller &controller, rpc::DevicetreeNode::Client &bus, std::string name,
            uint16_t address)
      : controller_(controller), bus_(bus), name_(std::move(name)), address_(address) {}

  base::rpc::Handled transfer(TransferContext context) override {
    auto given = context.params().getWrite();
    std::vector<uint8_t> read;
    auto status = co_await controller_.transfer(address_, {given.begin(), given.end()},
                                                context.params().getReadCount(), read);
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.results().setRead(capnp::Data::Reader(read.data(), read.size()));
    context.reply();
    co_return;
  }

  base::rpc::Handled node(NodeContext context) override {
    auto request = bus_.childRequest();
    request.setName(name_.c_str());
    auto opened = co_await request.send();
    if (!opened.ok()) {
      context.fail(opened.status());
      co_return;
    }
    context.handles.node = opened.handles.node.take();
    context.reply();
    co_return;
  }

  base::rpc::Handled describe(DescribeContext context) override {
    auto request = bus_.childRequest();
    request.setName(name_.c_str());
    auto opened = co_await request.send();
    if (!opened.ok()) {
      context.fail(opened.status());
      co_return;
    }
    base::rpc::Client transport(controller_.executor(), opened.handles.node.take(),
                                rpc::DevicetreeNode::kInterfaceId);
    rpc::DevicetreeNode::Client node(transport);
    transport.start();
    auto answer = co_await node.interruptRequest().send();
    transport.stop();
    if (!answer.ok()) {
      context.fail(answer.status());
      co_return;
    }
    context.results().setAddress(address_);
    context.results().setInterrupt(answer.results().getInterrupt());
    context.reply();
    co_return;
  }

private:
  Controller &controller_;
  rpc::DevicetreeNode::Client &bus_;
  std::string name_;
  uint16_t address_;
};

// Opening the controller's own device provides nothing, as with every bus.
class Callers : public rpc::DeviceProvider::Service {
public:
  base::rpc::Handled connect(ConnectContext context) override {
    held_.emplace_back(context.paramHandles.client.take());
    context.reply();
    co_return;
  }

private:
  std::vector<base::Channel> held_;
};

class AppleI2c : public rpc::DriverProvider::Service {
public:
  explicit AppleI2c(base::Executor &executor) : executor_(executor) {}

  base::rpc::Handled bind(BindContext context) override {
    auto description = context.params().getDevice();
    std::string name = description.getName().cStr();
    base::Pageset pages{context.paramHandles.registers.release()};
    base::Interrupt interrupt = context.paramHandles.interrupt.take();
    base::Channel told = context.paramHandles.manager.take();
    if (!context.paramHandles.transport.valid() || !told.valid()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto bus = std::make_unique<Bus>(executor_, name, context.paramHandles.transport.take(),
                                     std::move(told));
    try {
      if (!bus->controller.map(static_cast<size_t>(description.getRegisterOffset()),
                               static_cast<size_t>(description.getRegisterSize()), std::move(pages),
                               std::move(interrupt))) {
        base::logError("Declining %s: it arrived without its registers or its interrupt.",
                       name.c_str());
        context.fail(SystemCallError::kNotFound);
        co_return;
      }
    } catch (const std::exception &thrown) {
      base::logError("Could not attach %s: %s.", name.c_str(), thrown.what());
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto pair = base::Channel::create();
    bus->provider =
        std::make_unique<rpc::DeviceProvider::Server>(executor_, std::move(pair.first), callers_);
    bus->provider->start();
    context.handles.provider = std::move(pair.second);
    context.reply();
    buses_.push_back(std::move(bus));
    executor_.spawn(run(*buses_.back(), description.getNode()));
    co_return;
  }

private:
  struct Served {
    std::unique_ptr<I2cDevice> device;
    std::unique_ptr<rpc::I2cDevice::Server> server;
  };

  struct Bus {
    Bus(base::Executor &executor, const std::string &name, base::Channel transport,
        base::Channel told)
        : transport(executor, std::move(transport), rpc::DevicetreeNode::kInterfaceId),
          node(this->transport), controller(executor, name, node),
          managerTransport(executor, std::move(told), rpc::DeviceManager::kInterfaceId),
          manager(managerTransport) {
      this->transport.start();
      managerTransport.start();
    }

    base::rpc::Client transport;
    rpc::DevicetreeNode::Client node;
    Controller controller;
    base::rpc::Client managerTransport;
    rpc::DeviceManager::Client manager;
    std::unique_ptr<rpc::DeviceProvider::Server> provider;
    std::vector<Served> served;
  };

  base::Task run(Bus &bus, uint32_t node) {
    auto found = co_await bus.node.childrenRequest().send();
    std::string names;
    if (found.ok()) {
      for (auto child : found.results().getChildren()) {
        std::string name = child.getName().cStr();
        if (!child.getIdentifiers().size() || (child.getAddress() > kLargestAddress)) {
          continue;
        }

        Served served;
        auto pair = base::Channel::create();
        served.device = std::make_unique<I2cDevice>(bus.controller, bus.node, name,
                                                    static_cast<uint16_t>(child.getAddress()));
        served.server = std::make_unique<rpc::I2cDevice::Server>(executor_, std::move(pair.first),
                                                                 *served.device);
        served.server->start();

        auto request = bus.manager.publishRequest();
        request.setParent(node);
        request.setName(name.c_str());
        auto given = child.getIdentifiers();
        auto identifiers = request.initIdentifiers(given.size());
        for (unsigned i = 0; i < given.size(); ++i) {
          identifiers.set(i, given[i]);
        }
        request.setMessageRequester(0xffffffff);
        request.handles.transport = std::move(pair.second);
        auto published = co_await request.send();
        if (!published.ok()) {
          base::logError("Publishing %s failed with %ld.", name.c_str(),
                         static_cast<long>(published.status()));
          continue;
        }
        bus.served.push_back(std::move(served));
        names += (names.empty() ? "" : ", ") + name.substr(name.rfind('/') + 1);
      }
    }
    base::logInfo("Took %s: Apple I2C controller, with %s.", bus.controller.name().c_str(),
                  names.empty() ? "nothing on it" : names.c_str());
    co_await bus.manager.enumeratedRequest().send();
  }

  base::Executor &executor_;
  Callers callers_;
  std::vector<std::unique_ptr<Bus>> buses_;
};

class Provider : public rpc::Provider::Service {
public:
  Provider(base::Executor &executor, AppleI2c &driver) : executor_(executor), driver_(driver) {}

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
  AppleI2c &driver_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace desktop::apple_i2c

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

  desktop::apple_i2c::AppleI2c driver(executor);
  desktop::apple_i2c::Provider answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
  server.start();
  executor.run();
  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}

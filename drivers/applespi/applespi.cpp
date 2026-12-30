/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Apple SPI controller driver
 *   Desktop Drivers
 **********************************************************/
#include "../firmware/firmware.h"

#include <algorithm>
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/system/time.h>
#include <base/timer.h>
#include <base/vmar.h>
#include <cstdint>
#include <device.capnp.h>
#include <device.rpc.h>
#include <devicetree.capnp.h>
#include <devicetree.rpc.h>
#include <exception>
#include <gpio.capnp.h>
#include <gpio.rpc.h>
#include <memory>
#include <optional>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <spi.capnp.h>
#include <spi.rpc.h>
#include <string>
#include <vector>

// The SPI controllers of Apple's processors, behind one of which a Mac laptop's keyboard and
// touchpad are. Each has one device, on chip select 0, which this publishes with a channel that
// transfers to it. The processor moves the bytes through the controller's FIFOs.
//
// The registers and the order they are used in are those of OpenBSD's aplspi.c (ISC). The
// controller of a Mac's flash chip never reaches this driver: the Devicetree service does not
// publish it. See drivers/i2c.md#spi.
namespace desktop::apple_spi {
namespace {
constexpr size_t kPageSize = 0x1000;
constexpr size_t kRegistersSize = 0x158;

constexpr size_t kControl = 0x00;
constexpr uint32_t kControlRun = 0xd;
constexpr size_t kConfiguration = 0x04;
constexpr uint32_t kConfigurationIdle = 1u << 18;
constexpr uint32_t kConfigurationTransfer = kConfigurationIdle | (1u << 5);
constexpr size_t kStatus = 0x08;
constexpr size_t kPins = 0x0c;
constexpr uint32_t kDeselected = 1u << 1;
constexpr size_t kTransmit = 0x10;
constexpr size_t kReceive = 0x20;
constexpr size_t kDivider = 0x30;
constexpr size_t kReceiveCount = 0x34;
constexpr size_t kClockIdle = 0x38;
constexpr size_t kTransmitCount = 0x4c;
constexpr size_t kLevels = 0x10c;
constexpr size_t kShift = 0x150;
constexpr uint32_t kShiftOverridesSelect = 1u << 24;
constexpr size_t kPinControl = 0x154;
constexpr uint32_t kKeepSelect = 1u << 1;
constexpr uint32_t kSelectIdleHigh = 1u << 9;

constexpr uint32_t kFifoSize = 16;
constexpr uint32_t kSmallestDivider = 2;
constexpr uint32_t kLargestDivider = 2047;

// More than any protocol here transfers at once, so that nothing holds the bus for long.
constexpr uint32_t kLongestTransfer = 4096;
constexpr uint32_t kLongestPause = 10 * 1000;

// How long a FIFO is given to move before a transfer is given up, in nanoseconds.
constexpr uint64_t kPatience = 10 * 1000 * 1000;

// How long to wait for the pins' controller, in microseconds.
constexpr uint64_t kGpioPatience = 5000 * 1000;

uint64_t now() {
  uint64_t nanoseconds = 0;
  (void)base::clockGet(Clock::kMonotonic, &nanoseconds);
  return nanoseconds;
}

// What a device's node says of how it is driven. Delays are in nanoseconds.
struct Timing {
  uint32_t hertz = 0;
  uint32_t beforeFirst = 0;
  uint32_t afterLast = 0;
  uint32_t betweenSelects = 0;
};

// A property holding one number, or zero.
base::Async<uint32_t> number(rpc::DevicetreeNode::Client &node, const char *name) {
  auto request = node.propertyRequest();
  request.setName(name);
  auto answer = co_await request.send();
  uint32_t value = 0;
  if (answer.ok() && (answer.results().getValue().size() == sizeof(value))) {
    for (auto byte : answer.results().getValue()) {
      value = (value << 8) | byte;
    }
  }
  co_return value;
}
} // namespace

class Controller {
public:
  Controller(base::Executor &executor, std::string name)
      : executor_(executor), name_(std::move(name)), lock_(executor) {}

  const std::string &name() const { return name_; }

  // Maps the registers without touching them, since they may have no power yet.
  bool map(size_t offset, size_t size, base::Pageset pages) {
    if (!pages.valid() || (size < kRegistersSize)) {
      return false;
    }
    auto extent = (offset + size + kPageSize - 1) & ~(kPageSize - 1);
    pages_ = std::move(pages);
    mapping_ = base::Vmar::reserve(kCurrentAddressSpace, extent);
    registers_ = reinterpret_cast<volatile uint8_t *>(
                     mapping_.map(pages_, extent, MemoryPermissions::kReadWrite,
                                  MemoryCache::kStrongUncacheable, 0, mapping_.start())) +
                 offset;
    return true;
  }

  // Takes over the chip select, and sets the clock for the one device.
  void start(uint32_t clock, const Timing &timing) {
    timing_ = timing;
    at(kPins) = kDeselected;
    at(kShift) = at(kShift) & ~kShiftOverridesSelect;
    at(kPinControl) = (at(kPinControl) & ~kSelectIdleHigh) | kKeepSelect;

    auto divider =
        std::clamp((clock + timing.hertz - 1) / timing.hertz, kSmallestDivider, kLargestDivider);
    at(kControl) = 0;
    at(kDivider) = divider << 1;
    at(kClockIdle) = 0;
    at(kConfiguration) = kConfigurationIdle;
    at(kControl) = kControlRun;
    deselected_ = now();
  }

  base::Async<std::optional<std::vector<uint8_t>>> transfer(std::vector<uint8_t> write,
                                                            uint32_t pause, uint32_t readCount) {
    auto held = co_await lock_.lock();
    auto rested = now() - deselected_;
    if (rested < timing_.betweenSelects) {
      co_await wait(timing_.betweenSelects - rested);
    }

    std::vector<uint8_t> read(readCount);
    at(kPins) = 0;
    co_await wait(timing_.beforeFirst);
    auto moved = write.empty() || exchange(write.data(), nullptr, write.size());
    if (moved && !read.empty()) {
      if (!write.empty()) {
        co_await wait(uint64_t{pause} * 1000);
      }
      moved = exchange(nullptr, read.data(), read.size());
    }
    co_await wait(timing_.afterLast);
    at(kPins) = kDeselected;
    deselected_ = now();
    if (!moved) {
      base::logError("%s did not finish a transfer.", name_.c_str());
      co_return std::nullopt;
    }
    co_return read;
  }

private:
  volatile uint32_t &at(size_t offset) const {
    return *reinterpret_cast<volatile uint32_t *>(registers_ + offset);
  }

  base::Async<bool> wait(uint64_t nanoseconds) {
    if (nanoseconds) {
      auto timer = base::Timer::create();
      timer.setAfter(std::chrono::microseconds((nanoseconds + 999) / 1000));
      (void)co_await base::Awaitable(executor_, timer.handle());
    }
    co_return true;
  }

  // Moves `length` bytes each way at once, as SPI does. No more are sent than there is room to
  // receive, so this can be held up between any two without losing one.
  bool exchange(const uint8_t *out, uint8_t *in, size_t length) {
    at(kTransmitCount) = static_cast<uint32_t>(length);
    at(kReceiveCount) = static_cast<uint32_t>(length);
    at(kConfiguration) = kConfigurationTransfer;

    size_t sent = 0;
    size_t received = 0;
    auto deadline = now() + kPatience;
    while (received < length) {
      auto levels = uint32_t{at(kLevels)};
      auto arrived = (levels >> 24) & 0xff;
      auto waiting = (levels >> 8) & 0xff;
      if (arrived) {
        deadline = now() + kPatience;
      } else if (now() > deadline) {
        break;
      }
      for (; arrived && (received < length); --arrived, ++received) {
        auto value = uint32_t{at(kReceive)};
        if (in) {
          in[received] = static_cast<uint8_t>(value);
        }
      }
      for (; (sent < length) && (sent - received < kFifoSize) && (waiting < kFifoSize);
           ++sent, ++waiting) {
        at(kTransmit) = out ? out[sent] : 0;
      }
    }

    at(kConfiguration) = kConfigurationIdle;
    at(kStatus) = uint32_t{at(kStatus)};
    if (received < length) {
      // Empties both FIFOs, so the next transfer does not begin with this one's bytes.
      at(kControl) = 0;
      at(kControl) = kControlRun;
      return false;
    }
    return true;
  }

  base::Executor &executor_;
  std::string name_;
  base::AsyncMutex lock_;
  base::Pageset pages_;
  base::Vmar mapping_;
  volatile uint8_t *registers_ = nullptr;
  Timing timing_;
  uint64_t deselected_ = 0;
};

class SpiDevice : public rpc::SpiDevice::Service {
public:
  SpiDevice(Controller &controller, rpc::DevicetreeNode::Client &bus, std::string name)
      : controller_(controller), bus_(bus), name_(std::move(name)) {}

  base::rpc::Handled transfer(TransferContext context) override {
    auto write = context.params().getWrite();
    auto pause = context.params().getPause();
    auto readCount = context.params().getReadCount();
    if ((!write.size() && !readCount) || (write.size() > kLongestTransfer) ||
        (readCount > kLongestTransfer) || (pause > kLongestPause)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    auto read = co_await controller_.transfer({write.begin(), write.end()}, pause, readCount);
    if (!read) {
      context.fail(SystemCallError::kTimedOut);
      co_return;
    }
    context.results().setRead(capnp::Data::Reader(read->data(), read->size()));
    context.reply();
    co_return;
  }

  base::rpc::Handled node(NodeContext context) override {
    auto request = bus_.childRequest();
    request.setName(name_.c_str());
    auto answer = co_await request.send();
    if (!answer.ok()) {
      context.fail(answer.status());
      co_return;
    }
    context.handles.node = answer.handles.node.take();
    context.reply();
    co_return;
  }

private:
  Controller &controller_;
  rpc::DevicetreeNode::Client &bus_;
  std::string name_;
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

class AppleSpi : public rpc::DriverProvider::Service {
public:
  explicit AppleSpi(base::Executor &executor) : executor_(executor) {}

  base::rpc::Handled bind(BindContext context) override {
    auto description = context.params().getDevice();
    std::string name = description.getName().cStr();
    base::Pageset pages{context.paramHandles.registers.release()};
    base::Channel told = context.paramHandles.manager.take();
    if (!context.paramHandles.transport.valid() || !told.valid()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto bus = std::make_unique<Bus>(executor_, name, context.paramHandles.transport.take(),
                                     std::move(told));
    try {
      if (!bus->controller.map(static_cast<size_t>(description.getRegisterOffset()),
                               static_cast<size_t>(description.getRegisterSize()),
                               std::move(pages))) {
        base::logError("Declining %s: it arrived without its registers.", name.c_str());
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
  struct Bus {
    Bus(base::Executor &executor, const std::string &name, base::Channel transport,
        base::Channel told)
        : controller(executor, name),
          transport(executor, std::move(transport), rpc::DevicetreeNode::kInterfaceId),
          node(this->transport),
          managerTransport(executor, std::move(told), rpc::DeviceManager::kInterfaceId),
          manager(managerTransport) {
      this->transport.start();
      managerTransport.start();
    }

    Controller controller;
    base::rpc::Client transport;
    rpc::DevicetreeNode::Client node;
    base::rpc::Client managerTransport;
    rpc::DeviceManager::Client manager;
    std::unique_ptr<rpc::DeviceProvider::Server> provider;
    std::unique_ptr<SpiDevice> device;
    std::unique_ptr<rpc::SpiDevice::Server> server;
  };

  // Reports `enumerated` at once, as every bus bind owes one and the pins' controller may not have
  // its driver yet; publishing afterwards starts a binding pass of its own.
  base::Task run(Bus &bus, uint32_t node) {
    co_await bus.manager.enumeratedRequest().send();

    // Looked for before anything is turned on: a controller with nothing to drive stays as it is.
    auto children = co_await bus.node.childrenRequest().send();
    if (!children.ok() || (children.results().getChildren().size() != 1) ||
        children.results().getChildren()[0].getAddress()) {
      base::logInfo("%s has no one device to drive; leaving it alone.",
                    bus.controller.name().c_str());
      co_return;
    }
    auto child = children.results().getChildren()[0];
    std::string name = child.getName().cStr();

    auto timing = co_await timingOf(bus, name);
    auto clock = co_await bus.node.clockRequest().send();
    if (!clock.ok() || !clock.results().getHertz() || !timing.hertz) {
      base::logError("%s: the devicetree does not say how fast to drive %s.",
                     bus.controller.name().c_str(), name.c_str());
      co_return;
    }

    auto powered = co_await bus.node.powerOnRequest().send();
    if (!powered.ok()) {
      base::logError("%s has no power: %ld.", bus.controller.name().c_str(),
                     static_cast<long>(powered.status()));
      co_return;
    }
    if (!(co_await selectPins(bus))) {
      co_return;
    }
    bus.controller.start(clock.results().getHertz(), timing);

    auto pair = base::Channel::create();
    bus.device = std::make_unique<SpiDevice>(bus.controller, bus.node, name);
    bus.server =
        std::make_unique<rpc::SpiDevice::Server>(executor_, std::move(pair.first), *bus.device);
    bus.server->start();

    auto request = bus.manager.publishRequest();
    request.setParent(node);
    request.setName(name.c_str());
    auto names = child.getIdentifiers();
    auto identifiers = request.initIdentifiers(names.size());
    for (unsigned i = 0; i < names.size(); ++i) {
      identifiers.set(i, names[i]);
    }
    request.setMessageRequester(0xffffffff);
    request.handles.transport = std::move(pair.second);
    auto published = co_await request.send();
    if (!published.ok()) {
      base::logError("Publishing %s failed with %ld.", name.c_str(),
                     static_cast<long>(published.status()));
      co_return;
    }
    base::logInfo("Took %s: Apple SPI controller, %s at up to %u kHz.",
                  bus.controller.name().c_str(), name.c_str(), timing.hertz / 1000);
  }

  base::Async<Timing> timingOf(Bus &bus, std::string name) {
    Timing timing;
    auto request = bus.node.childRequest();
    request.setName(name.c_str());
    auto opened = co_await request.send();
    if (!opened.ok()) {
      co_return timing;
    }
    base::rpc::Client transport(executor_, opened.handles.node.take(),
                                rpc::DevicetreeNode::kInterfaceId);
    rpc::DevicetreeNode::Client node(transport);
    transport.start();
    timing.hertz = co_await number(node, "spi-max-frequency");
    timing.beforeFirst = co_await number(node, "spi-cs-setup-delay-ns");
    timing.afterLast = co_await number(node, "spi-cs-hold-delay-ns");
    timing.betweenSelects = co_await number(node, "spi-cs-inactive-delay-ns");
    transport.stop();
    co_return timing;
  }

  // Connects the controller to its pins, through the driver of the controller they are on.
  base::Async<bool> selectPins(Bus &bus) {
    auto wanted = co_await bus.node.pinsRequest().send();
    if (!wanted.ok()) {
      co_return false;
    }
    for (auto pin : wanted.results().getPins()) {
      auto channel = co_await drivers::openByFirmwareName(
          executor_, "gpio", pin.getController().cStr(), kGpioPatience);
      if (!channel.valid()) {
        base::logError("%s's pins are on %s, which has no driver.", bus.controller.name().c_str(),
                       pin.getController().cStr());
        co_return false;
      }
      base::rpc::Client transport(executor_, std::move(channel), rpc::Gpio::kInterfaceId);
      rpc::Gpio::Client gpio(transport);
      transport.start();
      auto request = gpio.selectRequest();
      request.setPin(pin.getPin());
      request.setFunction(pin.getFunction());
      auto selected = co_await request.send();
      transport.stop();
      if (!selected.ok()) {
        base::logError("%s could not have pin %u: %ld.", bus.controller.name().c_str(),
                       pin.getPin(), static_cast<long>(selected.status()));
        co_return false;
      }
    }
    co_return true;
  }

  base::Executor &executor_;
  Callers callers_;
  std::vector<std::unique_ptr<Bus>> buses_;
};

class Provider : public rpc::Provider::Service {
public:
  Provider(base::Executor &executor, AppleSpi &driver) : executor_(executor), driver_(driver) {}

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
  AppleSpi &driver_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace desktop::apple_spi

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

  desktop::apple_spi::AppleSpi driver(executor);
  desktop::apple_spi::Provider answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
  server.start();
  executor.run();
  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}

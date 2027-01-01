/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Driver of a Mac's USB-C port controllers
 *   Desktop Drivers
 **********************************************************/
#include "../firmware/firmware.h"
#include "../gpio.h"
#include "chip.h"

#include <base/async.h>
#include <base/channel.h>
#include <base/event.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/timer.h>
#include <base/waiters.h>
#include <chrono>
#include <cstdint>
#include <device.capnp.h>
#include <device.rpc.h>
#include <gpio.capnp.h>
#include <gpio.rpc.h>
#include <i2c.capnp.h>
#include <i2c.rpc.h>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <usbc.capnp.h>
#include <usbc.rpc.h>
#include <vector>

// The chips that run a Mac's USB-C ports, and its MagSafe one, each on an I2C bus. They settle each
// connection by themselves, and this tells the ports' USB driver what they settled. chip.h has
// what is read and the little that is written. See drivers/README.md#a-macs-usb-c-ports.
namespace desktop::apple_typec {
namespace {
using namespace std::chrono_literals;

// How long the pins' controller is given to get its driver, in microseconds.
constexpr uint64_t kGpioPatience = 30 * 1000 * 1000;

// How long a state has to hold before it is told, as Linux has it.
constexpr auto kSettling = 500ms;

// How long an interrupt no chip here owns to is left: one of a chip that has yet to be bound.
constexpr auto kUnowned = 100ms;
} // namespace

// One port's chip.
class Port : public rpc::UsbcPort::Service {
public:
  Port(base::Executor &executor, std::string name, base::Channel transport)
      : executor_(executor), name_(std::move(name)),
        transport_(executor, std::move(transport), rpc::I2cDevice::kInterfaceId),
        device_(transport_), changed_(executor) {
    transport_.start();
  }

  const std::string &name() const { return name_; }
  rpc::I2cDevice::Client &device() { return device_; }

  // Turns the chip's interrupts off, whatever firmware asked of them.
  base::Async<bool> quiet() {
    co_return co_await write(Register::kInterruptMask, 0) &&
        co_await write(Register::kInterruptClear, ~uint64_t{0});
  }

  // Turns on those this wants, and reads the first state, which is told as it is.
  base::Async<bool> start() {
    started_ = co_await write(Register::kInterruptMask, kWanted) && co_await read();
    if (started_) {
      tell();
    }
    co_return started_;
  }

  // The chip's bus has gone, so it is asked nothing more. It is offered again with its bus.
  void leave() { started_ = false; }

  // Looks whether the interrupt was this chip's, and what changed if so.
  base::Async<bool> service() {
    auto events = started_ ? co_await readRegister(Register::kInterruptEvents, 8) : std::nullopt;
    if (!events || !*events) {
      co_return false;
    }
    (void)co_await write(Register::kInterruptClear, *events);
    if (co_await read()) {
      if (!seen_.plugged) {
        tell();
      } else if (seen_ != told_) {
        executor_.spawn(settle(++serial_));
      }
    }
    co_return true;
  }

  base::rpc::Handled watch(WatchContext context) override {
    auto generation = context.params().getGeneration();
    while (!generation_ || (generation == generation_)) {
      co_await changed_;
    }
    context.results().setGeneration(generation_);
    auto state = context.results().initState();
    state.setPlugged(told_.plugged);
    state.setFlipped(told_.flipped);
    state.setUsb2(told_.usb2);
    state.setUsb3(told_.usb3);
    state.setDisplayPort(told_.displayPort);
    state.setThunderbolt(told_.thunderbolt);
    state.setHost(told_.host);
    context.reply();
    co_return;
  }

private:
  base::Async<std::optional<uint64_t>> readRegister(Register which, uint32_t size) {
    auto request = device_.transferRequest();
    const uint8_t at = static_cast<uint8_t>(which);
    request.setWrite(capnp::Data::Reader(&at, 1));
    request.setReadCount(1 + size);
    auto answer = co_await request.send();
    if (!answer.ok()) {
      base::logError("%s: register %02x could not be read: %ld.", name_.c_str(), at,
                     static_cast<long>(answer.status()));
      co_return std::nullopt;
    }
    auto bytes = answer.results().getRead();
    co_return decodeRead({bytes.begin(), bytes.size()});
  }

  base::Async<bool> write(Register which, uint64_t value) {
    auto bytes = encodeWrite(which, value);
    if (!bytes) {
      co_return false;
    }
    auto request = device_.transferRequest();
    request.setWrite(capnp::Data::Reader(bytes->data(), bytes->size()));
    auto answer = co_await request.send();
    if (!answer.ok()) {
      base::logError("%s: register %02x could not be written: %ld.", name_.c_str(),
                     static_cast<unsigned>(which), static_cast<long>(answer.status()));
    }
    co_return answer.ok();
  }

  base::Async<bool> read() {
    auto status = co_await readRegister(Register::kStatus, 4);
    auto data = co_await readRegister(Register::kDataStatus, 4);
    if (!status || !data) {
      co_return false;
    }
    base::logDebug("%s is %08llx, %08llx.", name_.c_str(), static_cast<unsigned long long>(*status),
                   static_cast<unsigned long long>(*data));
    seen_ = stateOf(*status, *data);
    co_return true;
  }

  // Tells the state once it has held for a while: nothing else may have been seen since.
  base::Task settle(uint64_t serial) {
    auto timer = base::Timer::create();
    timer.setAfter(kSettling);
    (void)co_await base::Awaitable(executor_, timer.handle());
    if (serial == serial_) {
      tell();
    }
  }

  void tell() {
    ++serial_;
    if (generation_ && (seen_ == told_)) {
      return;
    }
    told_ = seen_;
    ++generation_;
    base::logInfo(
        "%s has %s%s%s%s%s.", name_.c_str(), told_.plugged ? "a plug in it" : "nothing in it",
        told_.usb3   ? ", for USB 3"
        : told_.usb2 ? ", for USB 2"
                     : "",
        told_.displayPort ? ", for DisplayPort" : "", told_.thunderbolt ? ", for Thunderbolt" : "",
        (told_.usb2 || told_.usb3) ? (told_.host ? " as the host" : " as the device") : "");
    changed_.notify();
  }

  base::Executor &executor_;
  std::string name_;
  base::rpc::Client transport_;
  rpc::I2cDevice::Client device_;
  base::Waiters changed_;
  bool started_ = false;

  // What the chip said last, and what this said last. The serial counts what was seen, so that a
  // state that did not hold is not told.
  State seen_;
  State told_;
  uint64_t serial_ = 0;
  uint64_t generation_ = 0;
};

// The pin that says a chip has an interrupt, which a Mac's chips share.
class Line {
public:
  Line(base::Executor &executor, std::string controller, uint16_t pin)
      : executor_(executor), controller_(std::move(controller)), pin_(pin), lock_(executor) {}

  bool is(const std::string &controller, uint16_t pin) const {
    return (controller == controller_) && (pin == pin_);
  }

  // Adds a chip, whose interrupts are off, and claims the pin for the first.
  base::Async<bool> add(Port &port, bool level, bool activeLow) {
    auto held = co_await lock_.lock();
    if (!event_.valid() && !co_await claim(level, activeLow)) {
      co_return false;
    }
    ports_.push_back(&port);
    co_return true;
  }

private:
  base::Async<bool> claim(bool level, bool activeLow) {
    auto channel =
        co_await drivers::openByFirmwareName(executor_, "gpio", controller_, kGpioPatience);
    if (!channel.valid()) {
      base::logError("%s has no driver, and the USB-C ports' interrupt is on it.",
                     controller_.c_str());
      co_return false;
    }
    transport_ =
        std::make_unique<base::rpc::Client>(executor_, std::move(channel), rpc::Gpio::kInterfaceId);
    gpio_ = std::make_unique<rpc::Gpio::Client>(*transport_);
    transport_->start();

    auto request = gpio_->claimRequest();
    request.setPin(pin_);
    request.setLevel(level);
    request.setActiveLow(activeLow);
    auto claimed = co_await request.send();
    if (!claimed.ok()) {
      base::logError("The USB-C ports' interrupt, pin %u, could not be claimed: %ld.", pin_,
                     static_cast<long>(claimed.status()));
      co_return false;
    }
    event_ = claimed.handles.event.take();
    executor_.spawn(pump());
    co_return true;
  }

  // The pin is up for as long as any chip has an interrupt, and fires again if one is left.
  base::Task pump() {
    for (;;) {
      base::Awaitable fired(executor_, event_.handle(), drivers::kGpioFired | kSignalPeerClosed);
      if ((co_await fired != SystemCallError::kSuccess) || (fired.observed() & kSignalPeerClosed)) {
        base::logError("The controller of the USB-C ports' interrupt has gone.");
        co_return;
      }
      event_.signal(drivers::kGpioFired, 0);

      auto owned = false;
      for (size_t i = 0; i < ports_.size(); ++i) {
        owned = co_await ports_[i]->service() || owned;
      }
      if (!owned) {
        auto timer = base::Timer::create();
        timer.setAfter(kUnowned);
        (void)co_await base::Awaitable(executor_, timer.handle());
      }

      auto request = gpio_->acknowledgeRequest();
      request.setPin(pin_);
      if (!(co_await request.send()).ok()) {
        base::logError("The USB-C ports' interrupt could not be acknowledged.");
        co_return;
      }
    }
  }

  base::Executor &executor_;
  std::string controller_;
  uint16_t pin_;
  base::AsyncMutex lock_;
  std::unique_ptr<base::rpc::Client> transport_;
  std::unique_ptr<rpc::Gpio::Client> gpio_;
  base::Event event_;
  std::vector<Port *> ports_;
};

// Hands a port to those that open it.
class Callers : public rpc::DeviceProvider::Service {
public:
  Callers(base::Executor &executor, Port &port) : executor_(executor), port_(port) {}

  base::rpc::Handled connect(ConnectContext context) override {
    auto server = std::make_unique<rpc::UsbcPort::Server>(
        executor_, context.paramHandles.client.take(), port_);
    server->start();
    servers_.push_back(std::move(server));
    context.reply();
    co_return;
  }

  base::rpc::Handled detach(DetachContext context) override {
    port_.leave();
    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  Port &port_;
  std::vector<std::unique_ptr<rpc::UsbcPort::Server>> servers_;
};

class AppleTypeC : public rpc::DriverProvider::Service {
public:
  explicit AppleTypeC(base::Executor &executor) : executor_(executor) {}

  base::rpc::Handled bind(BindContext context) override {
    std::string name = context.params().getDevice().getName().cStr();
    if (!context.paramHandles.transport.valid()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto bound = std::make_unique<Bound>(executor_, name, context.paramHandles.transport.take());
    auto pair = base::Channel::create();
    bound->provider = std::make_unique<rpc::DeviceProvider::Server>(
        executor_, std::move(pair.first), bound->callers);
    bound->provider->start();
    context.handles.provider = std::move(pair.second);
    context.reply();
    bound_.push_back(std::move(bound));
    executor_.spawn(run(bound_.back()->port));
    co_return;
  }

private:
  struct Bound {
    Bound(base::Executor &executor, const std::string &name, base::Channel transport)
        : port(executor, name, std::move(transport)), callers(executor, port) {}

    Port port;
    Callers callers;
    std::unique_ptr<rpc::DeviceProvider::Server> provider;
  };

  // After bind's reply, since the pins' controller may be waiting for its own driver.
  base::Task run(Port &port) {
    auto described = co_await port.device().describeRequest().send();
    if (!described.ok() || !described.results().getInterrupt().getPresent()) {
      base::logError("%s has no interrupt.", port.name().c_str());
      co_return;
    }
    auto interrupt = described.results().getInterrupt();
    if (!co_await port.quiet() ||
        !co_await lineFor(interrupt.getController().cStr(), interrupt.getPin())
             .add(port, interrupt.getLevel(), interrupt.getActiveLow()) ||
        !co_await port.start()) {
      base::logError("%s could not be started.", port.name().c_str());
    }
  }

  Line &lineFor(const std::string &controller, uint16_t pin) {
    for (auto &line : lines_) {
      if (line->is(controller, pin)) {
        return *line;
      }
    }
    lines_.push_back(std::make_unique<Line>(executor_, controller, pin));
    return *lines_.back();
  }

  base::Executor &executor_;
  std::vector<std::unique_ptr<Line>> lines_;
  std::vector<std::unique_ptr<Bound>> bound_;
};

class Provider : public rpc::Provider::Service {
public:
  Provider(base::Executor &executor, AppleTypeC &driver) : executor_(executor), driver_(driver) {}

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
  AppleTypeC &driver_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace desktop::apple_typec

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

  desktop::apple_typec::AppleTypeC driver(executor);
  desktop::apple_typec::Provider answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
  server.start();
  executor.run();
  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}

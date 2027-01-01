/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Apple GPIO controller driver
 *   Desktop Drivers
 **********************************************************/
#include "../gpio.h"

#include <base/async.h>
#include <base/channel.h>
#include <base/event.h>
#include <base/executor.h>
#include <base/interrupt.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/vmar.h>
#include <cstdint>
#include <device.capnp.h>
#include <device.rpc.h>
#include <devicetree.capnp.h>
#include <devicetree.rpc.h>
#include <exception>
#include <gpio.capnp.h>
#include <gpio.rpc.h>
#include <map>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <vector>

// The pin controllers of Apple's processors, of which a Mac has several: one register for each pin,
// and seven interrupt lines any pin can be given to. This uses the first. It serves pins as
// interrupts, drives them as outputs and connects them to the chip's own functions, one at a time
// as it is asked to: a pin nobody asks for is left as firmware set it.
//
// The registers are those of OpenBSD's aplpinctrl.c (ISC). See drivers/i2c.md.
namespace desktop::apple_gpio {
namespace {
constexpr size_t kPageSize = 0x1000;
constexpr size_t kRegistersSize = 0x1000;
constexpr uint16_t kPinLimit = 512;

// A pin's register is at four times its number. The interrupts pending on a line, a bit for each
// pin, are read and cleared at kStatus, a word for every 32 pins.
constexpr size_t kStatus = 0x800;
constexpr unsigned kPinsPerWord = 32;

// A pin register's fields. The level is what the pin reads, or what it is driven to.
constexpr uint32_t kLevel = 1u << 0;
constexpr unsigned kModeShift = 1;
constexpr uint32_t kModeMask = 7u << kModeShift;
constexpr uint32_t kModeOutput = 1u << kModeShift;
constexpr uint32_t kModeLevelHigh = 2u << kModeShift;
constexpr uint32_t kModeLevelLow = 3u << kModeShift;
constexpr uint32_t kModeEdgeRising = 4u << kModeShift;
constexpr uint32_t kModeEdgeFalling = 5u << kModeShift;
constexpr uint32_t kModeInterruptOff = 7u << kModeShift;
constexpr unsigned kFunctionShift = 5;
constexpr uint32_t kFunctionMask = 3u << kFunctionShift;
constexpr uint32_t kInputEnable = 1u << 9;
constexpr uint32_t kLineMask = 7u << 16;

// Firmware has fixed the pin's configuration until the machine restarts.
constexpr uint32_t kLocked = 1u << 21;

uint32_t interruptMode(bool level, bool activeLow) {
  if (level) {
    return activeLow ? kModeLevelLow : kModeLevelHigh;
  }
  return activeLow ? kModeEdgeFalling : kModeEdgeRising;
}
} // namespace

class Controller {
public:
  Controller(base::Executor &executor, std::string name)
      : executor_(executor), name_(std::move(name)) {}

  const std::string &name() const { return name_; }
  uint16_t pins() const { return pins_; }

  bool attach(size_t offset, size_t size, uint16_t pins, base::Pageset pages,
              base::Interrupt interrupt) {
    if (!pages.valid() || !interrupt.valid() || (size < kRegistersSize) || !pins ||
        (pins > kPinLimit)) {
      return false;
    }

    auto extent = (offset + size + kPageSize - 1) & ~(kPageSize - 1);
    pins_ = pins;
    pages_ = std::move(pages);
    interrupt_ = std::move(interrupt);
    mapping_ = base::Vmar::reserve(kCurrentAddressSpace, extent);
    registers_ = reinterpret_cast<volatile uint8_t *>(
                     mapping_.map(pages_, extent, MemoryPermissions::kReadWrite,
                                  MemoryCache::kStrongUncacheable, 0, mapping_.start())) +
                 offset;
    return true;
  }

  bool level(uint16_t pin) const { return read(pin) & kLevel; }

  // Configures a pin as an interrupt on the first line and turns it on. kExists for one that is
  // claimed, and kAccessDenied for one firmware locked.
  SystemCallError claim(uint16_t pin, bool level, bool activeLow, base::Event event) {
    if (auto held = claimed_.find(pin); held != claimed_.end()) {
      if (!drivers::claimEnded(held->second.event)) {
        return SystemCallError::kExists;
      }
      claimed_.erase(held);
    }
    auto value = read(pin);
    if (value & kLocked) {
      return SystemCallError::kAccessDenied;
    }

    // Off while its status is cleared of whatever it was before.
    value &= ~(kLevel | kModeMask | kFunctionMask | kLineMask);
    value |= kInputEnable;
    write(pin, value | kModeInterruptOff);
    clear(pin);
    auto mode = interruptMode(level, activeLow);
    claimed_.emplace(pin, Claim{std::move(event), mode});
    write(pin, value | mode);

    // Not before: a controller none of whose pins is claimed may be another processor's to use, as
    // the SMC's is.
    if (!pumping_) {
      pumping_ = true;
      executor_.spawn(pump());
    }
    return SystemCallError::kSuccess;
  }

  bool acknowledge(uint16_t pin) {
    auto claimed = claimed_.find(pin);
    if (claimed == claimed_.end()) {
      return false;
    }
    setMode(pin, claimed->second.mode);
    return true;
  }

  SystemCallError drive(uint16_t pin, bool high) {
    if (claimed_.contains(pin)) {
      return SystemCallError::kExists;
    }
    auto value = read(pin);
    if (value & kLocked) {
      return SystemCallError::kAccessDenied;
    }
    value &= ~(kLevel | kModeMask | kFunctionMask);
    write(pin, value | kModeOutput | (high ? kLevel : 0));
    return SystemCallError::kSuccess;
  }

  SystemCallError select(uint16_t pin, uint8_t function) {
    if (claimed_.contains(pin)) {
      return SystemCallError::kExists;
    }
    auto value = read(pin);
    auto wanted = (value & ~kFunctionMask) | (uint32_t{function} << kFunctionShift);
    if (wanted == value) {
      return SystemCallError::kSuccess;
    }
    if (value & kLocked) {
      return SystemCallError::kAccessDenied;
    }
    write(pin, wanted);
    return SystemCallError::kSuccess;
  }

private:
  struct Claim {
    base::Event event;
    uint32_t mode = 0;
  };

  volatile uint32_t &at(size_t offset) const {
    return *reinterpret_cast<volatile uint32_t *>(registers_ + offset);
  }
  uint32_t read(uint16_t pin) const { return at(size_t{pin} * 4); }
  void write(uint16_t pin, uint32_t value) { at(size_t{pin} * 4) = value; }
  void setMode(uint16_t pin, uint32_t mode) { write(pin, (read(pin) & ~kModeMask) | mode); }
  void clear(uint16_t pin) {
    at(kStatus + pin / kPinsPerWord * sizeof(uint32_t)) = 1u << (pin % kPinsPerWord);
  }

  // Finds the pins that fired, turns each off until it is acknowledged and tells its consumer. One
  // nobody claimed stays off. True if any had fired.
  bool service() {
    auto found = false;
    for (unsigned word = 0; word * kPinsPerWord < pins_; ++word) {
      auto &status = at(kStatus + word * sizeof(uint32_t));
      auto pending = uint32_t{status};
      for (unsigned bit = 0; bit < kPinsPerWord; ++bit) {
        auto pin = static_cast<uint16_t>(word * kPinsPerWord + bit);
        if (!(pending & (1u << bit)) || (pin >= pins_)) {
          continue;
        }
        found = true;

        // A level still asserted sets the status again for as long as the pin is on.
        setMode(pin, kModeInterruptOff);
        status = 1u << bit;
        auto claimed = claimed_.find(pin);
        if (claimed == claimed_.end()) {
          base::logInfo("%s pin %u interrupted with nothing to tell; turning it off.",
                        name_.c_str(), pin);
        } else if (!claimed->second.event.signalPeer(0, drivers::kGpioFired)) {
          base::logInfo("%s pin %u's consumer is gone; leaving it off.", name_.c_str(), pin);
          claimed_.erase(claimed);
        }
      }
    }
    return found;
  }

  // As every driver of a wired line does: the pins are quiet before the line is acknowledged, and
  // are read again afterwards for one that fired between. See "Acknowledging" in drivers/README.md.
  base::Task pump() {
    for (;;) {
      auto raised = co_await base::Awaitable(executor_, interrupt_.handle());
      if (raised != SystemCallError::kSuccess) {
        base::logError("%s's interrupt failed with %ld.", name_.c_str(), static_cast<long>(raised));
        co_return;
      }
      service();
      interrupt_.acknowledge();
      while (service()) {
      }
    }
  }

  base::Executor &executor_;
  std::string name_;
  uint16_t pins_ = 0;
  base::Pageset pages_;
  base::Vmar mapping_;
  volatile uint8_t *registers_ = nullptr;
  base::Interrupt interrupt_;
  bool pumping_ = false;
  std::map<uint16_t, Claim> claimed_;
};

class GpioService : public rpc::Gpio::Service {
public:
  explicit GpioService(Controller &controller) : controller_(controller) {}

  base::rpc::Handled claim(ClaimContext context) override {
    auto pin = context.params().getPin();
    auto pair = base::EventRef::create();
    auto status = has(pin)
                      ? controller_.claim(pin, context.params().getLevel(),
                                          context.params().getActiveLow(), std::move(pair.first))
                      : SystemCallError::kOutOfBounds;
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    base::logInfo("%s pin %u is an interrupt, %s, active %s.", controller_.name().c_str(), pin,
                  context.params().getLevel() ? "level-triggered" : "edge-triggered",
                  context.params().getActiveLow() ? "low" : "high");
    context.handles.event = std::move(pair.second);
    context.reply();
    co_return;
  }

  base::rpc::Handled acknowledge(AcknowledgeContext context) override {
    if (!controller_.acknowledge(context.params().getPin())) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled read(ReadContext context) override {
    auto pin = context.params().getPin();
    if (!has(pin)) {
      context.fail(SystemCallError::kOutOfBounds);
      co_return;
    }
    context.results().setLevel(controller_.level(pin));
    context.reply();
    co_return;
  }

  base::rpc::Handled drive(DriveContext context) override {
    auto pin = context.params().getPin();
    finish(context, has(pin) ? controller_.drive(pin, context.params().getHigh())
                             : SystemCallError::kOutOfBounds);
    co_return;
  }

  base::rpc::Handled select(SelectContext context) override {
    auto pin = context.params().getPin();
    auto function = context.params().getFunction();
    finish(context, (has(pin) && (function <= (kFunctionMask >> kFunctionShift)))
                        ? controller_.select(pin, function)
                        : SystemCallError::kOutOfBounds);
    co_return;
  }

private:
  bool has(uint16_t pin) const { return pin < controller_.pins(); }

  template <typename Context> static void finish(Context &context, SystemCallError status) {
    if (status == SystemCallError::kSuccess) {
      context.reply();
    } else {
      context.fail(status);
    }
  }

  Controller &controller_;
};

class Callers : public rpc::DeviceProvider::Service {
public:
  Callers(base::Executor &executor, GpioService &service)
      : executor_(executor), service_(service) {}

  base::rpc::Handled connect(ConnectContext context) override {
    auto server = std::make_unique<rpc::Gpio::Server>(executor_, context.paramHandles.client.take(),
                                                      service_);
    server->start();
    servers_.push_back(std::move(server));
    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  GpioService &service_;
  std::vector<std::unique_ptr<rpc::Gpio::Server>> servers_;
};

class AppleGpio : public rpc::DriverProvider::Service {
public:
  explicit AppleGpio(base::Executor &executor) : executor_(executor) {}

  base::rpc::Handled bind(BindContext context) override {
    auto description = context.params().getDevice();
    std::string name = description.getName().cStr();
    auto offset = static_cast<size_t>(description.getRegisterOffset());
    auto size = static_cast<size_t>(description.getRegisterSize());
    auto line = description.getInterruptNumber();
    base::Pageset pages{context.paramHandles.registers.release()};
    base::Interrupt interrupt = context.paramHandles.interrupt.take();
    base::Channel manager = context.paramHandles.manager.take();
    if (!context.paramHandles.transport.valid()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    // Its registers can be touched only once it has power.
    base::rpc::Client transport(executor_, context.paramHandles.transport.take(),
                                rpc::DevicetreeNode::kInterfaceId);
    rpc::DevicetreeNode::Client node(transport);
    transport.start();
    auto request = node.propertyRequest();
    request.setName("apple,npins");
    auto count = co_await request.send();
    auto powered = co_await node.powerOnRequest().send();
    uint32_t pins = 0;
    if (count.ok() && (count.results().getValue().size() == sizeof(pins))) {
      for (auto byte : count.results().getValue()) {
        pins = (pins << 8) | byte;
      }
    }
    transport.stop();
    if (!powered.ok() || (pins > kPinLimit)) {
      base::logError("Declining %s: it has no power, or no pins.", name.c_str());
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto held = std::make_unique<Held>(executor_, name);
    try {
      if (!held->controller.attach(offset, size, static_cast<uint16_t>(pins), std::move(pages),
                                   std::move(interrupt))) {
        base::logError("Declining %s: it arrived without its registers, interrupt or pins.",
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
    held->provider = std::make_unique<rpc::DeviceProvider::Server>(executor_, std::move(pair.first),
                                                                   held->callers);
    held->provider->start();
    base::logInfo("Took %s: Apple GPIO controller, %u pins, interrupt %u.", name.c_str(), pins,
                  line);
    held_.push_back(std::move(held));
    context.handles.provider = std::move(pair.second);
    context.reply();
    co_return;
  }

private:
  struct Held {
    Held(base::Executor &executor, const std::string &name)
        : controller(executor, name), service(controller), callers(executor, service) {}

    Controller controller;
    GpioService service;
    Callers callers;
    std::unique_ptr<rpc::DeviceProvider::Server> provider;
  };

  base::Executor &executor_;
  std::vector<std::unique_ptr<Held>> held_;
};

class Provider : public rpc::Provider::Service {
public:
  Provider(base::Executor &executor, AppleGpio &driver) : executor_(executor), driver_(driver) {}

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
  AppleGpio &driver_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace desktop::apple_gpio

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

  desktop::apple_gpio::AppleGpio driver(executor);
  desktop::apple_gpio::Provider answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
  server.start();
  executor.run();
  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}

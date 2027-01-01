/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPIO controller driver
 *   Desktop Drivers
 **********************************************************/
#include "../gpio.h"

#include <array>
#include <base/channel.h>
#include <base/event.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/interrupt.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/server.h>
#include <base/vmar.h>
#include <cstdint>
#include <device.capnp.h>
#include <device.rpc.h>
#include <exception>
#include <gpio.capnp.h>
#include <gpio.rpc.h>
#include <map>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <vector>

// The GPIO controller in AMD's processors since Carrizo (ACPI AMDI0030): one 32-bit register per
// pin, and one interrupt line for every pin. It is the line the EliteBook's touchpad signals on,
// pin
// 18. This serves pins as interrupts to the drivers of the devices wired to them; it does not drive
// pins as outputs or change their functions, which firmware has set.
//
// The register layout and the order of operations follow Linux's pinctrl-amd.c (GPL-2.0), the
// description of these registers this driver was written from. It takes only what the hardware
// dictates, offsets, bit positions and sequence, and none of that file's code. See
// drivers/i2c.md.
namespace desktop::amd_gpio {
namespace {
constexpr size_t kPageSize = 0x1000;

// A pin's register is at four times its number. The pin numbers are not contiguous: 63's offset
// is the master register, and status registers sit past the last pin with an interrupt.
constexpr size_t kMasterRegister = 0xfc;
constexpr uint32_t kEndOfInterrupt = 1u << 29;

// Which groups of four pins have an interrupt pending: bit n covers pins 4n to 4n+3, 46 bits in
// all.
constexpr size_t kStatusLow = 0x2f8;
constexpr size_t kStatusHigh = 0x2fc;
constexpr unsigned kStatusGroups = 46;
constexpr uint16_t kPins = kStatusGroups * 4;
constexpr uint16_t kMasterPin = kMasterRegister / 4;

constexpr size_t kRegistersSize = 0x300;

// A pin register's fields.
constexpr uint32_t kLevelTriggered = 1u << 8;
constexpr unsigned kActiveLevelShift = 9;
constexpr uint32_t kActiveLevelMask = 0x3u << kActiveLevelShift;
constexpr uint32_t kActiveLow = 0x1u << kActiveLevelShift;
constexpr uint32_t kInterruptEnable = 1u << 11;

// Set to deliver the pin's interrupt; clear to hold it. The name is AMD's, the sense the opposite
// of what it suggests.
constexpr uint32_t kInterruptUnmasked = 1u << 12;
constexpr uint32_t kWakeS0i3 = 1u << 13;
constexpr uint32_t kWakeS3 = 1u << 14;

// The level the pin's pad reads now.
constexpr uint32_t kPinStatus = 1u << 16;
// Pending status, cleared by writing one.
constexpr uint32_t kInterruptStatus = 1u << 28;
constexpr uint32_t kWakeStatus = 1u << 29;
constexpr uint32_t kPending = kInterruptStatus | kWakeStatus;

// How many times configuring a pin waits for the controller to show its enable bit, which it hides
// while a debounce timer runs. Linux waits without a bound; this gives up, since a pin that never
// settles would otherwise hang the driver.
constexpr unsigned kSettlePolls = 100000;
} // namespace

class Controller {
public:
  explicit Controller(base::Executor &executor) : executor_(executor) {}

  bool attach(::Device::Reader description, PagesetHandle pages, InterruptHandle line) {
    // Adopted first, so a declined device's handles are closed with this object.
    auto offset = static_cast<size_t>(description.getRegisterOffset());
    auto size = static_cast<size_t>(description.getRegisterSize());
    auto extent = ((offset + size) + kPageSize - 1) & ~(kPageSize - 1);
    pages_ = base::Pageset(pages);
    interrupt_ = base::Interrupt(base::InterruptRef(line));
    if (!pages_.valid() || !interrupt_.valid() || (size < kRegistersSize)) {
      return false;
    }

    mapping_ = base::Vmar::reserve(kCurrentAddressSpace, extent);
    registers_ = reinterpret_cast<volatile uint8_t *>(
                     mapping_.map(pages_, extent, MemoryPermissions::kReadWrite,
                                  MemoryCache::kStrongUncacheable, 0, mapping_.start())) +
                 offset;

    // As Linux does at startup: no pin wakes the machine from sleep. A suspend is woken through
    // ACPI's events instead (see services/acpi/acpi.md#suspending). Pins firmware enabled as
    // interrupts are left enabled, and the first that fires with nobody to tell is turned off
    // (see service).
    for (uint16_t pin = 0; pin < kPins; ++pin) {
      if (pin == kMasterPin) {
        continue;
      }
      auto value = read(pin);
      if (value & (kWakeS0i3 | kWakeS3)) {
        write(pin, value & ~(kWakeS0i3 | kWakeS3 | kPending));
      }
    }

    executor_.spawn(pump());
    return true;
  }

  // The level a pin reads now. False for a pin the controller does not have.
  bool level(uint16_t pin, bool &high) const {
    if ((pin >= kPins) || (pin == kMasterPin)) {
      return false;
    }
    high = (read(pin) & kPinStatus) != 0;
    return true;
  }

  // Configures a pin as an interrupt and enables it. False for a pin the controller does not have
  // or one that does not settle.
  bool claim(uint16_t pin, bool level, bool activeLow, base::Event event) {
    if ((pin >= kPins) || (pin == kMasterPin)) {
      return false;
    }
    if (auto held = claimed_.find(pin); held != claimed_.end()) {
      if (!drivers::claimEnded(held->second)) {
        return false;
      }
      claimed_.erase(held);
    }

    auto value = read(pin) & ~kPending;
    value &= ~(kLevelTriggered | kActiveLevelMask | kInterruptEnable | kInterruptUnmasked);
    if (level) {
      value |= kLevelTriggered;
    }
    if (activeLow) {
      value |= kActiveLow;
    }

    // Linux's sequence: write the new trigger with the interrupt enabled but held, wait for the
    // enable bit to read back (the controller hides it while a debounce timer runs), then clear any
    // status the change raised.
    write(pin, value | kInterruptEnable);
    unsigned polls = 0;
    while (!(read(pin) & kInterruptEnable)) {
      if (++polls == kSettlePolls) {
        write(pin, value);
        return false;
      }
    }
    write(pin, value | kInterruptStatus);

    claimed_.emplace(pin, std::move(event));
    write(pin, value | kInterruptEnable | kInterruptUnmasked);
    return true;
  }

  // Keeps every pin's register, the trigger, enable and debounce settings claims and firmware
  // made, which the controller loses with its power. Linux's amd_gpio_suspend keeps the same.
  void suspend() {
    for (uint16_t pin = 0; pin < kPins; ++pin) {
      saved_[pin] = read(pin);
    }
  }

  // Writes them back, without the status bits, which would clear an interrupt raised meanwhile
  // rather than report it.
  void resume() {
    for (uint16_t pin = 0; pin < kPins; ++pin) {
      if (pin != kMasterPin) {
        write(pin, saved_[pin] & ~kPending);
      }
    }
  }

  // Delivers a claimed pin's interrupt again, its device having been serviced.
  bool acknowledge(uint16_t pin) {
    if (!claimed_.contains(pin)) {
      return false;
    }
    write(pin, (read(pin) & ~kPending) | kInterruptUnmasked);
    return true;
  }

private:
  uint32_t read(uint16_t pin) const {
    return *reinterpret_cast<volatile uint32_t *>(registers_ + size_t{pin} * 4);
  }

  void write(uint16_t pin, uint32_t value) {
    *reinterpret_cast<volatile uint32_t *>(registers_ + size_t{pin} * 4) = value;
  }

  uint32_t readAt(size_t offset) const {
    return *reinterpret_cast<volatile uint32_t *>(registers_ + offset);
  }

  void writeAt(size_t offset, uint32_t value) {
    *reinterpret_cast<volatile uint32_t *>(registers_ + offset) = value;
  }

  // Finds the pins that fired, holds each claimed one and tells its consumer, and turns off any
  // nobody claimed, then signals end of interrupt to the controller. True if any pin was pending.
  bool service() {
    uint64_t status = (uint64_t{readAt(kStatusHigh)} << 32) | readAt(kStatusLow);
    status &= (uint64_t{1} << kStatusGroups) - 1;
    auto found = false;

    for (unsigned group = 0; status; ++group) {
      if (!(status & (uint64_t{1} << group))) {
        continue;
      }
      status &= ~(uint64_t{1} << group);

      for (uint16_t pin = static_cast<uint16_t>(group * 4); pin < group * 4 + 4; ++pin) {
        if (pin == kMasterPin) {
          continue;
        }
        auto value = read(pin);
        if (!(value & kPending) || !(value & kInterruptUnmasked)) {
          continue;
        }
        found = true;

        // Held until acknowledged; writing the status bits back clears them.
        value &= ~kInterruptUnmasked;
        auto claimed = claimed_.find(pin);
        if (claimed == claimed_.end()) {
          base::logInfo("GPIO pin %u interrupted with nothing to tell; turning it off.", pin);
          value &= ~kInterruptEnable;
        }
        write(pin, value);

        if (claimed != claimed_.end()) {
          if (!claimed->second.signalPeer(0, drivers::kGpioFired)) {
            // The consumer is gone. Its pin stays held, which keeps a still-asserted device from
            // interrupting with nobody to service it.
            base::logInfo("GPIO pin %u's consumer is gone; leaving it off.", pin);
            write(pin, (read(pin) & ~(kPending | kInterruptEnable)));
            claimed_.erase(claimed);
          }
        }
      }
    }

    writeAt(kMasterRegister, readAt(kMasterRegister) | kEndOfInterrupt);
    return found;
  }

  // The pins' status is the source and the work together: holding a pin and clearing its status
  // quiets it before the line is acknowledged, and the status is read again afterwards for a pin
  // that fired between. See "Acknowledging" in drivers/README.md.
  base::Task pump() {
    for (;;) {
      auto raised = co_await base::Awaitable(executor_, interrupt_.handle());
      if (raised != SystemCallError::kSuccess) {
        base::logError("The GPIO controller's interrupt failed with %ld.",
                       static_cast<long>(raised));
        co_return;
      }

      service();
      interrupt_.acknowledge();
      while (service()) {
      }
    }
  }

  base::Executor &executor_;
  base::Pageset pages_;
  base::Vmar mapping_;
  volatile uint8_t *registers_ = nullptr;
  base::Interrupt interrupt_;
  std::map<uint16_t, base::Event> claimed_;
  std::array<uint32_t, kPins> saved_ = {};
};

class GpioService : public rpc::Gpio::Service {
public:
  explicit GpioService(Controller &controller) : controller_(controller) {}

  base::rpc::Handled claim(ClaimContext context) override {
    auto pin = context.params().getPin();
    if ((pin >= kPins) || (pin == kMasterPin)) {
      context.fail(SystemCallError::kOutOfBounds);
      co_return;
    }

    auto pair = base::EventRef::create();
    if (!controller_.claim(pin, context.params().getLevel(), context.params().getActiveLow(),
                           std::move(pair.first))) {
      context.fail(SystemCallError::kExists);
      co_return;
    }

    base::logInfo("GPIO pin %u is an interrupt, %s, active %s.", pin,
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
    bool high = false;
    if (!controller_.level(context.params().getPin(), high)) {
      context.fail(SystemCallError::kOutOfBounds);
      co_return;
    }
    context.results().setLevel(high);
    context.reply();
    co_return;
  }

private:
  Controller &controller_;
};

class Callers : public rpc::DeviceProvider::Service {
public:
  Callers(base::Executor &executor, GpioService &service, Controller &controller)
      : executor_(executor), service_(service), controller_(controller) {}

  base::rpc::Handled suspend(SuspendContext context) override {
    controller_.suspend();
    context.reply();
    co_return;
  }

  base::rpc::Handled resume(ResumeContext context) override {
    controller_.resume();
    context.reply();
    co_return;
  }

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
  Controller &controller_;
  std::vector<std::unique_ptr<rpc::Gpio::Server>> servers_;
};

class AmdGpio : public rpc::DriverProvider::Service {
public:
  explicit AmdGpio(base::Executor &executor) : executor_(executor) {}

  base::rpc::Handled bind(BindContext context) override {
    auto description = context.params().getDevice();
    std::string name = description.getName().cStr();
    base::Channel manager = context.paramHandles.manager.take();

    auto controller = std::make_unique<Controller>(executor_);
    try {
      if (!controller->attach(description, context.paramHandles.registers.release(),
                              context.paramHandles.interrupt.release())) {
        base::logError("Declining %s: it arrived without its registers or interrupt.",
                       name.c_str());
        context.fail(SystemCallError::kNotFound);
        co_return;
      }
    } catch (const std::exception &thrown) {
      base::logError("Could not attach %s: %s.", name.c_str(), thrown.what());
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto held = std::make_unique<Held>(executor_, std::move(controller));
    auto pair = base::Channel::create();
    held->provider = std::make_unique<rpc::DeviceProvider::Server>(executor_, std::move(pair.first),
                                                                   held->callers);
    held->provider->start();

    base::logInfo("Took %s: AMD GPIO controller, interrupt %u.", name.c_str(),
                  description.getInterruptNumber());
    held_.push_back(std::move(held));
    context.handles.provider = std::move(pair.second);
    context.reply();
    co_return;
  }

private:
  struct Held {
    Held(base::Executor &executor, std::unique_ptr<Controller> taken)
        : controller(std::move(taken)), service(*controller),
          callers(executor, service, *controller) {}

    std::unique_ptr<Controller> controller;
    GpioService service;
    Callers callers;
    std::unique_ptr<rpc::DeviceProvider::Server> provider;
  };

  base::Executor &executor_;
  std::vector<std::unique_ptr<Held>> held_;
};

class Provider : public rpc::Provider::Service {
public:
  Provider(base::Executor &executor, AmdGpio &driver) : executor_(executor), driver_(driver) {}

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
  AmdGpio &driver_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace desktop::amd_gpio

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

  desktop::amd_gpio::AmdGpio driver(executor);
  desktop::amd_gpio::Provider answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
  server.start();
  executor.run();
  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}

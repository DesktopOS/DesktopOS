/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Driver of a Mac's USB-C ports
 *   Desktop Drivers
 **********************************************************/
#include "../firmware/firmware.h"
#include "../registers/registers.h"
#include "core.h"
#include "phy.h"

#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/system/device.h>
#include <base/system/time.h>
#include <base/waiters.h>
#include <cstdint>
#include <desktop/device_table.h>
#include <device.capnp.h>
#include <device.rpc.h>
#include <devicetree.capnp.h>
#include <devicetree.rpc.h>
#include <exception>
#include <memory>
#include <optional>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <usb.capnp.h>
#include <usb.rpc.h>
#include <usbc.capnp.h>
#include <usbc.rpc.h>
#include <vector>

// The USB side of a Mac's USB-C ports: each has a USB controller of its own behind a PHY. Both are
// off while nothing is plugged in, and are set up from nothing for each plug, without which a port
// sees only the first device ever plugged into it. Once this has made the controller a host it is
// an xHCI controller, which Xhci drives as it does any other. See
// drivers/README.md#a-macs-usb-c-ports.
namespace desktop::apple_usb {
namespace {
// Xhci's registers: what the controller has before those of core.h.
constexpr uint64_t kHostSize = 0x8000;

// What core.h reaches, in the device's first window and then its second.
constexpr uint64_t kCoreSize = 0xc708;
constexpr uint64_t kAppleSize = 0x44;

// How long the chip that runs the port is given to get its driver, in microseconds.
constexpr uint64_t kPortPatience = 30 * 1000 * 1000;

// The property naming the PHY, whose every window is the device's too.
constexpr const char *kPhyProperty = "phys";
} // namespace

// The registers of one port, as the devicetree gives them.
class MappedRegisters : public Registers {
public:
  base::Async<bool> map(rpc::DeviceManager::Client &manager, uint32_t phy) {
    for (uint32_t i = 0; i < kPhyWindows; ++i) {
      windows_[i] = co_await drivers::window(manager, phy + i);
      if (windows_[i].size() < kPhyWindowSizes[i]) {
        co_return false;
      }
    }
    core_ = co_await drivers::window(manager, 0);
    apple_ = co_await drivers::window(manager, 1);
    co_return (core_.size() >= kCoreSize) && (apple_.size() >= kAppleSize);
  }

  // How much of one of the PHY's windows there is.
  uint64_t size(Window window) const {
    return windows_[static_cast<size_t>(window) % kPhyWindows].size();
  }

  uint32_t read(Window window, uint32_t at) override { return *pointer(window, at); }
  void write(Window window, uint32_t at, uint32_t value) override { *pointer(window, at) = value; }

  void pause(uint32_t microseconds) override {
    uint64_t now = 0;
    (void)base::clockGet(Clock::kMonotonic, &now);
    for (auto end = now + uint64_t{microseconds} * 1000; now < end;) {
      (void)base::clockGet(Clock::kMonotonic, &now);
    }
  }

private:
  volatile uint32_t *pointer(Window window, uint32_t at) const {
    auto base = windows_[static_cast<size_t>(window) % kPhyWindows].base();
    if (window == Window::kController) {
      auto apple = at >= core_.size();
      base = apple ? apple_.base() : core_.base();
      at -= apple ? static_cast<uint32_t>(core_.size()) : 0;
    }
    return reinterpret_cast<volatile uint32_t *>(base + at);
  }

  drivers::Registers windows_[kPhyWindows];
  drivers::Registers core_;
  drivers::Registers apple_;
};

// What a port needs to be brought up, from what the chip that runs it says is in it. Nothing for a
// port with no USB in it, or whose other end is the host.
struct Wanted {
  Lanes lanes = Lanes::kNone;
  bool flipped = false;

  bool operator==(const Wanted &) const = default;
};

std::optional<Wanted> wantedFor(::UsbcState::Reader state) {
  if (!state.getHost() || !(state.getUsb2() || state.getUsb3())) {
    return std::nullopt;
  }
  // The fast lanes are for USB 3 unless something else has them all.
  auto taken = !state.getUsb3() && (state.getDisplayPort() || state.getThunderbolt());
  return Wanted{taken ? Lanes::kNone : Lanes::kUsb3, state.getFlipped()};
}

// One port. Xhci holds the controller from the time `next` tells it to run until it calls again to
// say that it has stopped, and the port is not turned off before.
class Port : public rpc::UsbHostSwitch::Service {
public:
  Port(base::Executor &executor, std::string name, base::Channel node, base::Channel manager)
      : executor_(executor), name_(std::move(name)),
        nodeTransport_(executor, std::move(node), rpc::DevicetreeNode::kInterfaceId),
        node_(nodeTransport_),
        managerTransport_(executor, std::move(manager), rpc::DeviceManager::kInterfaceId),
        manager_(managerTransport_), changed_(executor) {
    nodeTransport_.start();
    managerTransport_.start();
  }

  const std::string &name() const { return name_; }

  // Takes the port from whatever had it, and publishes its controller, turned off.
  base::Async<bool> start(uint32_t parent, uint64_t address, uint32_t interrupt) {
    auto powered = co_await node_.powerOnRequest().send();
    if (!powered.ok()) {
      base::logError("%s has no power: %ld.", name_.c_str(), static_cast<long>(powered.status()));
      co_return false;
    }
    if (!co_await describe()) {
      co_return false;
    }
    phy_->rest();

    auto pair = base::Channel::create();
    server_ = std::make_unique<rpc::UsbHostSwitch::Server>(executor_, std::move(pair.first), *this);
    server_->start();

    auto request = manager_.publishRequest();
    request.setParent(parent);
    request.setName((name_ + "/xhci").c_str());
    request.initIdentifiers(1).set(0, "xhci:switched");
    auto registers = request.initRegisters(1);
    registers[0].setAddress(address);
    registers[0].setSize(kHostSize);
    registers[0].setBusAddress(address);
    request.setInterruptNumber(interrupt);
    request.setInterruptFlags(kInterruptLevel);
    request.setMessageRequester(kNoRequester);
    request.handles.transport = std::move(pair.second);
    auto published = co_await request.send();
    if (!published.ok()) {
      base::logError("Publishing the controller of %s failed with %ld.", name_.c_str(),
                     static_cast<long>(published.status()));
      co_return false;
    }
    co_return true;
  }

  // Tells the manager that everything is published, which the start of the system waits for.
  base::Async<bool> finish() { co_return (co_await manager_.enumeratedRequest().send()).ok(); }

  // Follows what is plugged in, for as long as this runs.
  base::Task follow() {
    auto request = node_.connectedRequest();
    request.setPort(0);
    auto answer = co_await request.send();
    if (!answer.ok()) {
      base::logError("%s: the devicetree does not say what runs the port.", name_.c_str());
      co_return;
    }
    std::string chip = answer.results().getDevice().cStr();
    for (;;) {
      auto channel = co_await drivers::openByFirmwareName(executor_, "usbc", chip, kPortPatience);
      if (!channel.valid()) {
        base::logError("%s is off: %s, which runs the port, has no driver.", name_.c_str(),
                       chip.c_str());
        co_await change(std::nullopt);
        co_return;
      }
      base::rpc::Client transport(executor_, std::move(channel), rpc::UsbcPort::kInterfaceId);
      rpc::UsbcPort::Client port(transport);
      transport.start();
      uint64_t generation = 0;
      for (;;) {
        auto watch = port.watchRequest();
        watch.setGeneration(generation);
        auto state = co_await watch.send();
        if (!state.ok()) {
          // Its driver ended. What is in the port stays until the next one says otherwise.
          break;
        }
        generation = state.results().getGeneration();
        co_await change(wantedFor(state.results().getState()));
      }
      transport.stop();
    }
  }

  // See UsbHostSwitch. A call from a driver started again ends the one its predecessor was waiting
  // in.
  base::rpc::Handled next(NextContext context) override {
    auto running = context.params().getRunning();
    auto call = ++call_;
    held_ = running;
    changed_.notify();
    while ((call == call_) && ((on_ && !stopping_) == running)) {
      co_await changed_;
    }
    if (call != call_) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    held_ = true;
    context.results().setRun(!running);
    context.reply();
    co_return;
  }

private:
  // Maps the registers, and reads what the PHY is calibrated to.
  base::Async<bool> describe() {
    auto request = node_.companionRequest();
    request.setProperty(kPhyProperty);
    auto answer = co_await request.send();
    if (!answer.ok() || (answer.results().getRegions() != kPhyWindows) ||
        !co_await registers_.map(manager_, answer.results().getRegion())) {
      base::logError("%s does not have the registers its PHY needs.", name_.c_str());
      co_return false;
    }

    base::rpc::Client transport(executor_, answer.handles.node.take(),
                                rpc::DevicetreeNode::kInterfaceId);
    rpc::DevicetreeNode::Client node(transport);
    transport.start();
    Calibration calibration;
    const struct {
      const char *property;
      Tunings &tunings;
      Window window;
    } wanted[] = {
        {"apple,tunable-axi2af", calibration.fabric, Window::kFabric},
        {"apple,tunable-common-a", calibration.common[0], Window::kCore},
        {"apple,tunable-common-b", calibration.common[1], Window::kCore},
        {"apple,tunable-lane0-usb", calibration.usbLane[0], Window::kCore},
        {"apple,tunable-lane1-usb", calibration.usbLane[1], Window::kCore},
        {"apple,tunable-lane0-dp", calibration.displayLane[0], Window::kCore},
        {"apple,tunable-lane1-dp", calibration.displayLane[1], Window::kCore},
    };
    auto complete = true;
    for (const auto &each : wanted) {
      auto property = node.propertyRequest();
      property.setName(each.property);
      auto value = co_await property.send();
      std::optional<Tunings> tunings;
      if (value.ok() && value.results().getPresent()) {
        auto bytes = value.results().getValue();
        tunings = parseTunings({bytes.begin(), bytes.size()}, registers_.size(each.window));
      }
      if (!tunings) {
        base::logError("%s: the boot loader left no %s.", name_.c_str(), each.property);
        complete = false;
        break;
      }
      each.tunings = std::move(*tunings);
    }
    transport.stop();
    if (complete) {
      phy_ = std::make_unique<Phy>(registers_, std::move(calibration));
    }
    co_return complete;
  }

  base::Async<bool> change(std::optional<Wanted> wanted) {
    if (wanted == current_) {
      co_return true;
    }
    if (on_) {
      stopping_ = true;
      changed_.notify();
      while (held_) {
        co_await changed_;
      }
      core_.stop();
      phy_->stop();
      on_ = false;
      stopping_ = false;
      base::logInfo("%s is off.", name_.c_str());
    }
    current_ = wanted;
    if (wanted && bringUp(*wanted)) {
      on_ = true;
      changed_.notify();
    }
    co_return on_ == wanted.has_value();
  }

  bool bringUp(const Wanted &wanted) {
    phy_->host();
    if (!phy_->start(wanted.lanes, wanted.flipped)) {
      base::logError("The PHY of %s did not turn on.", name_.c_str());
      phy_->stop();
      return false;
    }
    phy_->release();
    if (!core_.start()) {
      base::logError("The USB controller of %s did not start: it says it is %08x.", name_.c_str(),
                     core_.identity());
      phy_->stop();
      return false;
    }
    core_.host();
    auto connected = phy_->connect();
    if (!connected) {
      base::logWarning("The PHY of %s did not connect its fast lanes, which leaves it USB 2.",
                       name_.c_str());
    } else if (!phy_->tested()) {
      base::logWarning("The PHY of %s did not answer its self-test.", name_.c_str());
    }
    base::logInfo("%s is a USB host (%08x), %s%s.", name_.c_str(), core_.identity(),
                  (connected && (wanted.lanes == Lanes::kUsb3)) ? "with USB 3" : "with USB 2 alone",
                  wanted.flipped ? ", its plug flipped" : "");
    return true;
  }

  base::Executor &executor_;
  std::string name_;
  base::rpc::Client nodeTransport_;
  rpc::DevicetreeNode::Client node_;
  base::rpc::Client managerTransport_;
  rpc::DeviceManager::Client manager_;
  std::unique_ptr<rpc::UsbHostSwitch::Server> server_;

  MappedRegisters registers_;
  std::unique_ptr<Phy> phy_;
  Core core_{registers_};

  // What the port was last asked to be, and whether it is on. While it is being turned off it waits
  // for Xhci to let go of the controller, which `held_` says it has.
  std::optional<Wanted> current_;
  bool on_ = false;
  bool stopping_ = false;
  bool held_ = false;
  uint64_t call_ = 0;
  base::Waiters changed_;
};

// Opening the port's own device provides nothing, as with every bus.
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

class AppleUsb : public rpc::DriverProvider::Service {
public:
  explicit AppleUsb(base::Executor &executor) : executor_(executor) {}

  base::rpc::Handled bind(BindContext context) override {
    auto description = context.params().getDevice();
    base::Channel node = context.paramHandles.transport.take();
    base::Channel manager = context.paramHandles.manager.take();

    // The line is the controller's, whose driver is given it only once this has let go of it.
    context.paramHandles.interrupt.take().reset();
    if (!node.valid() || !manager.valid() || !description.getInterruptNumber()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto bound = std::make_unique<Bound>(executor_, description.getName().cStr(), std::move(node),
                                         std::move(manager));
    auto pair = base::Channel::create();
    bound->provider =
        std::make_unique<rpc::DeviceProvider::Server>(executor_, std::move(pair.first), callers_);
    bound->provider->start();
    context.handles.provider = std::move(pair.second);
    auto parent = description.getNode();
    auto address = description.getRegisterAddress();
    auto interrupt = description.getInterruptNumber();
    context.reply();
    bound_.push_back(std::move(bound));
    executor_.spawn(run(bound_.back()->port, parent, address, interrupt));
    co_return;
  }

private:
  struct Bound {
    Bound(base::Executor &executor, std::string name, base::Channel node, base::Channel manager)
        : port(executor, std::move(name), std::move(node), std::move(manager)) {}

    Port port;
    std::unique_ptr<rpc::DeviceProvider::Server> provider;
  };

  base::Task run(Port &port, uint32_t parent, uint64_t address, uint32_t interrupt) {
    auto started = false;
    try {
      started = co_await port.start(parent, address, interrupt);
    } catch (const std::exception &thrown) {
      base::logError("Could not start %s: %s.", port.name().c_str(), thrown.what());
    }
    (void)co_await port.finish();
    if (started) {
      executor_.spawn(port.follow());
    }
  }

  base::Executor &executor_;
  Callers callers_;
  std::vector<std::unique_ptr<Bound>> bound_;
};

class Provider : public rpc::Provider::Service {
public:
  Provider(base::Executor &executor, AppleUsb &driver) : executor_(executor), driver_(driver) {}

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
  AppleUsb &driver_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace desktop::apple_usb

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

  desktop::apple_usb::AppleUsb driver(executor);
  desktop::apple_usb::Provider answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
  server.start();
  executor.run();
  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}

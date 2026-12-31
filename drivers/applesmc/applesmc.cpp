/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The system management controller of a Mac
 *   Desktop Drivers
 **********************************************************/
#include "../rtkit/coprocessor.h"

#include <acpi.capnp.h>
#include <acpi.rpc.h>
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/timer.h>
#include <base/waiters.h>
#include <chrono>
#include <cstdint>
#include <device.capnp.h>
#include <device.rpc.h>
#include <devicetree.capnp.h>
#include <devicetree.rpc.h>
#include <memory>
#include <optional>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <vector>

// The system management controller (SMC), a coprocessor that runs a Mac's power, battery and fans,
// and is asked here for one thing: to turn the machine off. Its node also names the values the
// machine's power chip keeps about starts and stops. See drivers/README.md#a-macs-smc.
namespace desktop::apple_smc {
namespace {
// Its own endpoint, whose messages are a command, an identifier the answer repeats, how many bytes
// the command moves and the key it is for. The bytes are in the coprocessor's memory.
constexpr uint32_t kEndpoint = 32;
constexpr uint8_t kWriteKey = 0x11;
constexpr uint8_t kWhereMemoryIs = 0x17;
constexpr uint8_t kNotification = 0x18;
constexpr unsigned kIdentifierShift = 12;
constexpr uint64_t kIdentifierMask = 0xf;
constexpr unsigned kSizeShift = 16;
constexpr unsigned kKeyShift = 32;

// How long it may take to answer, and how often to look.
constexpr unsigned kLooks = 1000;
constexpr std::chrono::microseconds kLook{1000};

// How long the machine is given to turn off once the SMC has answered that it will, which it does
// first.
constexpr std::chrono::seconds kTurningOff{10};

// A key or a value of four letters.
constexpr uint32_t letters(const char (&name)[5]) {
  return (uint32_t{static_cast<uint8_t>(name[0])} << 24) |
         (uint32_t{static_cast<uint8_t>(name[1])} << 16) |
         (uint32_t{static_cast<uint8_t>(name[2])} << 8) | static_cast<uint8_t>(name[3]);
}

// The key that says what the machine is about to do, which is the only one written, and its values:
// that it will turn off, and to do so now.
constexpr uint32_t kMachineState = letters("MBSE");
constexpr uint32_t kWillTurnOff = letters("offw");
constexpr uint32_t kTurnOff = letters("off1");

// The node under its own that names the power chip's values, and what it calls them: the stage the
// last start reached, whether the machine is to stay off, and how many starts failed or panicked.
constexpr char kRestarter[] = "dt:apple,smc-reboot";
constexpr char kStage[] = "boot_stage";
constexpr char kStayOff[] = "shutdown_flag";
constexpr char kFailedStarts[] = "boot_error_count";
constexpr char kPanics[] = "panic_count";
} // namespace

class Controller {
public:
  Controller(base::Executor &executor, std::string name, base::Channel transport)
      : executor_(executor), name_(std::move(name)), lock_(executor),
        transport_(executor, std::move(transport), rpc::DevicetreeNode::kInterfaceId),
        node_(transport_) {
    transport_.start();
  }

  const std::string &name() const { return name_; }

  base::Async<bool> start(rpc::DeviceManager::Client &manager, uint64_t memoryAddress,
                          const char *&reason) {
    memory_ = co_await rtkit::window(manager, 1);
    memoryAddress_ = memoryAddress;
    auto mailbox = co_await rtkit::companion(node_, manager, "mboxes");
    if (!memory_.base() || !mailbox) {
      reason = "its registers are not all there";
      co_return false;
    }
    auto powered = co_await node_.powerOnRequest().send();
    if (!powered.ok()) {
      reason = "it has no power";
      co_return false;
    }

    // It logs to memory of its own, so it is given none.
    rtkit::Host host;
    host.allocate = [](size_t) { return std::nullopt; };
    host.find = [this](uint64_t address, size_t size) { return find(address, size); };
    host.log = [this](const std::string &line) {
      base::logDebug("%s: %s", name_.c_str(), line.c_str());
    };
    coprocessor_ = std::make_unique<rtkit::Coprocessor>(executor_, name_, std::move(*mailbox),
                                                        std::move(host));
    if (!co_await coprocessor_->start()) {
      reason = coprocessor_->failure().c_str();
      co_return false;
    }
    if (!coprocessor_->open(kEndpoint, [this](uint64_t message) { take(message); })) {
      reason = "it has no endpoint for keys";
      co_return false;
    }

    // The one answer that is an address and nothing else.
    auto where = co_await ask(kWhereMemoryIs, 0, 0);
    values_ = where ? find(*where, sizeof(uint32_t)) : nullptr;
    if (!values_) {
      reason = "it did not say where its memory is";
      co_return false;
    }
    if (co_await findChip()) {
      (void)co_await forgetFailures();
    }
    co_return true;
  }

  // Returns only if the machine is still on. The SMC restarts it unless the power chip says that it
  // is to stay off.
  base::Async<bool> turnOff() {
    if (!co_await write(kWillTurnOff)) {
      co_return false;
    }
    (void)co_await setChip(kStage, 0);
    (void)co_await setChip(kStayOff, 1);
    if (!co_await write(kTurnOff)) {
      co_return false;
    }
    auto timer = base::Timer::create();
    timer.setAfter(kTurningOff);
    (void)co_await base::Awaitable(executor_, timer.handle());
    base::logError("%s did not turn the machine off.", name_.c_str());
    co_return false;
  }

  // Has the next start taken as one that was asked for, rather than as one after a failure.
  base::Async<bool> expectRestart() {
    auto stage = co_await setChip(kStage, 0);
    co_return co_await setChip(kStayOff, 0) && stage;
  }

private:
  // Finds the node that names the power chip's values. Without it the machine can only be asked to
  // turn off.
  base::Async<bool> findChip() {
    auto children = co_await node_.childrenRequest().send();
    if (!children.ok()) {
      co_return false;
    }
    for (auto child : children.results().getChildren()) {
      for (auto identifier : child.getIdentifiers()) {
        if (identifier != kRestarter) {
          continue;
        }
        auto request = node_.childRequest();
        request.setName(child.getName());
        auto opened = co_await request.send();
        if (!opened.ok()) {
          co_return false;
        }
        chipTransport_ = std::make_unique<base::rpc::Client>(executor_, opened.handles.node.take(),
                                                             rpc::DevicetreeNode::kInterfaceId);
        chip_ = std::make_unique<rpc::DevicetreeNode::Client>(*chipTransport_);
        chipTransport_->start();
        co_return true;
      }
    }
    co_return false;
  }

  // The firmware counts starts that fail, and enough of them have it start its recovery system in
  // place of this one.
  base::Async<bool> forgetFailures() {
    auto failed = co_await chip(kFailedStarts);
    auto panicked = co_await chip(kPanics);
    if (failed || panicked) {
      base::logWarning("%s: the firmware counted %u failed start(s) and %u panic(s).",
                       name_.c_str(), failed, panicked);
    }
    auto cleared = !failed || co_await setChip(kFailedStarts, 0);
    co_return (!panicked || co_await setChip(kPanics, 0)) && cleared;
  }

  // A value of the power chip's, or zero if it cannot be read.
  base::Async<uint8_t> chip(const char *which) {
    auto request = chip_->chipValueRequest();
    request.setName(which);
    auto answer = co_await request.send();
    if (!answer.ok()) {
      base::logError("%s: the power chip's %s could not be read (%ld).", name_.c_str(), which,
                     static_cast<long>(answer.status()));
      co_return 0;
    }
    co_return answer.results().getValue();
  }

  base::Async<bool> setChip(const char *which, uint8_t value) {
    if (!chip_) {
      co_return false;
    }
    auto request = chip_->setChipValueRequest();
    request.setName(which);
    request.setValue(value);
    auto answer = co_await request.send();
    if (!answer.ok()) {
      base::logError("%s: the power chip's %s could not be set (%ld).", name_.c_str(), which,
                     static_cast<long>(answer.status()));
    }
    co_return answer.ok();
  }

  volatile uint8_t *find(uint64_t address, size_t size) const {
    if ((address < memoryAddress_) || (address - memoryAddress_ > memory_.size()) ||
        (size > memory_.size() - (address - memoryAddress_))) {
      return nullptr;
    }
    return memory_.base() + (address - memoryAddress_);
  }

  void take(uint64_t message) {
    if ((message & 0xff) != kNotification) {
      answer_ = message;
    }
  }

  // Sends a command and waits for its answer.
  base::Async<std::optional<uint64_t>> ask(uint8_t command, uint32_t key, uint16_t size) {
    auto held = co_await lock_.lock();
    answer_.reset();
    identifier_ = (identifier_ + 1) & kIdentifierMask;
    coprocessor_->send(kEndpoint, command | (identifier_ << kIdentifierShift) |
                                      (uint64_t{size} << kSizeShift) |
                                      (uint64_t{key} << kKeyShift));
    auto timer = base::Timer::create();
    for (unsigned looks = 0; !answer_ && (looks < kLooks); ++looks) {
      timer.setAfter(kLook);
      (void)co_await base::Awaitable(executor_, timer.handle());
    }
    co_return answer_;
  }

  // Writes the machine's state, which nothing else here writes.
  base::Async<bool> write(uint32_t state) {
    *reinterpret_cast<volatile uint32_t *>(values_) = state;
    auto answer = co_await ask(kWriteKey, kMachineState, sizeof(state));
    if (!answer) {
      base::logError("%s did not answer.", name_.c_str());
      co_return false;
    }
    if (auto error = *answer & 0xff) {
      base::logError("%s refused to turn the machine off: %#llx.", name_.c_str(),
                     static_cast<unsigned long long>(error));
      co_return false;
    }
    co_return true;
  }

  base::Executor &executor_;
  std::string name_;
  base::AsyncMutex lock_;
  base::rpc::Client transport_;
  rpc::DevicetreeNode::Client node_;
  std::unique_ptr<rtkit::Coprocessor> coprocessor_;

  // The node that names the power chip's values, if there is one.
  std::unique_ptr<base::rpc::Client> chipTransport_;
  std::unique_ptr<rpc::DevicetreeNode::Client> chip_;

  // The coprocessor's memory, and where in it a key's value goes.
  rtkit::Registers memory_;
  uint64_t memoryAddress_ = 0;
  volatile uint8_t *values_ = nullptr;

  uint64_t identifier_ = 0;
  std::optional<uint64_t> answer_;
};

// The interface of the machine's firmware (services/acpi/acpi.capnp), of which it has what stops
// the machine. What it says of batteries, a lid and sleep is that there are none.
class Firmware : public rpc::Acpi::Service {
public:
  Firmware(base::Executor &executor, Controller &controller)
      : controller_(controller), events_(executor) {}

  base::rpc::Handled powerOff(PowerOffContext context) override {
    base::logInfo("Turning the machine off.");
    base::logSync();
    (void)co_await controller_.turnOff();
    context.fail(SystemCallError::kUnexpected);
    co_return;
  }

  // Fails once the power chip has been told, since what restarts a Mac is the kernel's: its
  // watchdog.
  base::rpc::Handled reset(ResetContext context) override {
    (void)co_await controller_.expectRestart();
    context.fail(SystemCallError::kNotFound);
    co_return;
  }

  // Never answers, since there are no events.
  base::rpc::Handled watch(WatchContext context) override {
    for (;;) {
      co_await events_;
    }
  }

  base::rpc::Handled batteries(BatteriesContext context) override {
    context.reply();
    co_return;
  }
  base::rpc::Handled acAdapter(AcAdapterContext context) override {
    context.reply();
    co_return;
  }
  base::rpc::Handled lid(LidContext context) override {
    context.reply();
    co_return;
  }
  base::rpc::Handled wirelessButton(WirelessButtonContext context) override {
    context.reply();
    co_return;
  }
  base::rpc::Handled sleepState(SleepStateContext context) override {
    context.reply();
    co_return;
  }

private:
  Controller &controller_;
  base::Waiters events_;
};

class Callers : public rpc::DeviceProvider::Service {
public:
  Callers(base::Executor &executor, Controller &controller)
      : executor_(executor), controller_(controller) {}

  base::rpc::Handled connect(ConnectContext context) override {
    auto caller =
        std::make_unique<Caller>(executor_, controller_, context.paramHandles.client.take());
    caller->server.start();
    callers_.push_back(std::move(caller));
    context.reply();
    co_return;
  }

private:
  struct Caller {
    Caller(base::Executor &executor, Controller &controller, base::Channel client)
        : firmware(executor, controller), server(executor, std::move(client), firmware) {}
    Firmware firmware;
    rpc::Acpi::Server server;
  };

  base::Executor &executor_;
  Controller &controller_;
  std::vector<std::unique_ptr<Caller>> callers_;
};

class AppleSmc : public rpc::DriverProvider::Service {
public:
  explicit AppleSmc(base::Executor &executor) : executor_(executor) {}

  base::rpc::Handled bind(BindContext context) override {
    auto description = context.params().getDevice();
    base::Channel told = context.paramHandles.manager.take();
    auto windows = description.getRegisters();
    if (!context.paramHandles.transport.valid() || !told.valid() || (windows.size() < 2)) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    base::rpc::Client managerTransport(executor_, std::move(told),
                                       rpc::DeviceManager::kInterfaceId);
    rpc::DeviceManager::Client manager(managerTransport);
    managerTransport.start();

    // Kept whether or not it starts, since a coprocessor that was woken has a task referring to it.
    controllers_.push_back(std::make_unique<Bound>(executor_, description.getName().cStr(),
                                                   context.paramHandles.transport.take()));
    auto &bound = *controllers_.back();
    const char *reason = nullptr;
    auto started = false;
    try {
      started = co_await bound.controller.start(manager, windows[1].getAddress(), reason);
    } catch (const std::exception &thrown) {
      base::logError("Could not attach %s: %s.", bound.controller.name().c_str(), thrown.what());
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    if (!started) {
      base::logError("Could not start %s: %s.", bound.controller.name().c_str(), reason);
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto pair = base::Channel::create();
    bound.provider = std::make_unique<rpc::DeviceProvider::Server>(executor_, std::move(pair.first),
                                                                   bound.callers);
    bound.provider->start();
    base::logInfo("Took %s: Apple SMC.", bound.controller.name().c_str());
    context.handles.provider = std::move(pair.second);
    context.reply();
    co_return;
  }

private:
  struct Bound {
    Bound(base::Executor &executor, std::string name, base::Channel transport)
        : controller(executor, std::move(name), std::move(transport)),
          callers(executor, controller) {}
    Controller controller;
    Callers callers;
    std::unique_ptr<rpc::DeviceProvider::Server> provider;
  };

  base::Executor &executor_;
  std::vector<std::unique_ptr<Bound>> controllers_;
};

class Provider : public rpc::Provider::Service {
public:
  Provider(base::Executor &executor, AppleSmc &driver) : executor_(executor), driver_(driver) {}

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
  AppleSmc &driver_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace desktop::apple_smc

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

  desktop::apple_smc::AppleSmc driver(executor);
  desktop::apple_smc::Provider answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
  server.start();
  executor.run();
  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}

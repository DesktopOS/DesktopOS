/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Apple HID over SPI driver
 *   Desktop Drivers
 **********************************************************/
#include "../firmware/firmware.h"
#include "../gpio.h"
#include "../hid/functions.h"
#include "../hid/touchpadservice.h"
#include "protocol.h"

#include <algorithm>
#include <array>
#include <base/async.h>
#include <base/channel.h>
#include <base/event.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/system/time.h>
#include <base/timer.h>
#include <cstdint>
#include <device.capnp.h>
#include <device.rpc.h>
#include <devicetree.capnp.h>
#include <devicetree.rpc.h>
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

// The keyboard and touchpad of Apple's laptops with an M1, which share a device on an SPI bus and a
// protocol of Apple's own (protocol.h). The keyboard is a HID device with a report descriptor, so
// it is published as one, for the class drivers every HID keyboard has. The touchpad describes
// itself as a mouse, and says where each contact is only in reports its descriptor does not cover,
// so its frames are read here and served as the `touchpad` class. See
// drivers/i2c.md#apples-hid-over-spi.
namespace desktop::apple_spi_hid {
namespace {
constexpr uint16_t kLongestAnswer = 512;

// Between a request and the status the device answers it with, in microseconds.
constexpr uint32_t kStatusPause = 100;
constexpr std::array<uint8_t, 4> kAccepted = {0xac, 0x27, 0x68, 0xd5};

// How long after refusing a request, as the device may just after it has sent a report, it is sent
// it again, in microseconds.
constexpr uint64_t kRefusedPause = 1000;

// How long the enable pin is held each way to reset the device, and how long it then takes to
// start, in microseconds.
constexpr uint64_t kResetHold = 5 * 1000;
constexpr uint64_t kStartTime = 50 * 1000;

// While it is being set up the device is asked for its answers, this often and this many times,
// and a request it does not take or answer is sent again.
constexpr uint64_t kAnswerInterval = 2 * 1000;
constexpr unsigned kAnswerPolls = 25;
constexpr unsigned kRequestTries = 3;

// How long to wait for the pins' controllers, in microseconds.
constexpr uint64_t kGpioPatience = 5000 * 1000;

// How many failed reads in a row end reading, rather than logging one per interrupt forever.
constexpr unsigned kFailureLimit = 16;

// More than a hand has fingers, and what the touchpad follows at once.
constexpr uint8_t kContacts = 11;

uint64_t now() {
  uint64_t nanoseconds = 0;
  (void)base::clockGet(Clock::kMonotonic, &nanoseconds);
  return nanoseconds / 1000;
}

// A pin of a controller, which is open for as long as this lasts.
struct GpioPin {
  GpioPin(base::Executor &executor, base::Channel channel, uint16_t pin)
      : transport(executor, std::move(channel), rpc::Gpio::kInterfaceId), gpio(transport),
        pin(pin) {
    transport.start();
  }

  base::rpc::Client transport;
  rpc::Gpio::Client gpio;
  uint16_t pin;
};
} // namespace

class AppleHidDevice : public hid::Transport {
public:
  AppleHidDevice(base::Executor &executor, std::string name, base::Channel transport)
      : executor_(executor), name_(std::move(name)),
        transport_(executor, std::move(transport), rpc::SpiDevice::kInterfaceId), spi_(transport_),
        keyboard_(executor, *this), touchpad_(executor), touchpadService_(touchpad_, surface_) {
    transport_.start();
  }

  const std::string &name() const { return name_; }
  hid::Functions &keyboard() { return keyboard_; }

  // Resets the device, asks it what it is and publishes what it has. False if it does not answer.
  base::Async<bool> start(rpc::DeviceManager::Client &manager, uint32_t parent) {
    if (!(co_await connectPins())) {
      co_return false;
    }
    if (!(co_await identify())) {
      co_return false;
    }
    auto keys = co_await startKeyboard(manager, parent);
    auto pad = co_await startTouchpad(manager, parent);
    if (!keys && !pad) {
      co_return false;
    }
    online_ = true;
    executor_.spawn(listen());
    co_return true;
  }

  bool gone() const override { return failed_; }

  // The keyboard has no feature reports, and no output report but its lights.
  base::Async<std::optional<std::vector<uint8_t>>> getFeature(uint8_t) override {
    co_return std::nullopt;
  }
  base::Async<bool> setFeature(uint8_t, std::vector<uint8_t>) override { co_return false; }
  base::Async<bool> setOutput(uint8_t id, std::vector<uint8_t> body, bool) override {
    if (id != static_cast<uint8_t>(Device::kKeyboard)) {
      co_return false;
    }
    body.insert(body.begin(), id);
    co_return co_await send(Device::kKeyboard, id, kSetLights, body,
                            static_cast<uint16_t>(body.size()));
  }

  bool servesTouchpad(uint64_t child) const { return child && (child == touchpadChild_); }
  void connectTouchpad(base::Channel client) {
    auto server =
        std::make_unique<rpc::Touchpad::Server>(executor_, std::move(client), touchpadService_);
    server->start();
    touchpadCallers_.push_back(std::move(server));
  }

private:
  // Claims the interrupt and resets the device with its enable pin, which leaves it on.
  base::Async<bool> connectPins() {
    auto opened = co_await spi_.nodeRequest().send();
    if (!opened.ok()) {
      co_return false;
    }
    base::rpc::Client transport(executor_, opened.handles.node.take(),
                                rpc::DevicetreeNode::kInterfaceId);
    rpc::DevicetreeNode::Client node(transport);
    transport.start();
    auto interrupt = co_await node.interruptRequest().send();
    auto enableRequest = node.pinRequest();
    enableRequest.setProperty("spien-gpios");
    auto enable = co_await enableRequest.send();
    transport.stop();
    if (!interrupt.ok() || !interrupt.results().getInterrupt().getPresent() || !enable.ok()) {
      base::logError("%s: the devicetree does not say what it is wired to.", name_.c_str());
      co_return false;
    }

    auto line = interrupt.results().getInterrupt();
    interrupt_ = co_await openPin(line.getController().cStr(), line.getPin());
    auto power = enable.results().getPin();
    enable_ = co_await openPin(power.getController().cStr(), power.getPin());
    if (!interrupt_ || !enable_) {
      co_return false;
    }

    auto claim = interrupt_->gpio.claimRequest();
    claim.setPin(line.getPin());
    claim.setLevel(line.getLevel());
    claim.setActiveLow(line.getActiveLow());
    auto claimed = co_await claim.send();
    if (!claimed.ok()) {
      base::logError("%s could not claim its interrupt: %ld.", name_.c_str(),
                     static_cast<long>(claimed.status()));
      co_return false;
    }
    event_ = claimed.handles.event.take();

    auto on = !power.getActiveLow();
    co_return (co_await drive(on, kResetHold)) && (co_await drive(!on, kResetHold)) &&
        (co_await drive(on, kStartTime));
  }

  base::Async<std::unique_ptr<GpioPin>> openPin(std::string controller, uint16_t pin) {
    auto channel =
        co_await drivers::openByFirmwareName(executor_, "gpio", controller, kGpioPatience);
    if (!channel.valid()) {
      base::logError("%s is wired to %s, which has no driver.", name_.c_str(), controller.c_str());
      co_return nullptr;
    }
    co_return std::make_unique<GpioPin>(executor_, std::move(channel), pin);
  }

  base::Async<bool> drive(bool high, uint64_t hold) {
    auto request = enable_->gpio.driveRequest();
    request.setPin(enable_->pin);
    request.setHigh(high);
    auto driven = co_await request.send();
    if (!driven.ok()) {
      base::logError("%s's enable pin could not be driven: %ld.", name_.c_str(),
                     static_cast<long>(driven.status()));
      co_return false;
    }
    co_return co_await sleep(hold);
  }

  base::Async<bool> identify() {
    // After two numbers whose meaning is not known: how many devices there are, then the USB
    // identifiers they would have.
    constexpr size_t kVendor = 6;
    constexpr size_t kProduct = 8;
    constexpr size_t kVersion = 10;
    auto number = [](const std::vector<uint8_t> &body, size_t at) {
      return static_cast<uint16_t>(body[at] | (body[at + 1] << 8));
    };

    auto about = co_await ask(Device::kInformation, static_cast<uint8_t>(Device::kInformation),
                              kGetInformation, {}, kLongestAnswer);
    if (!about || (about->size() < kVersion + 2)) {
      base::logError("%s did not say what it is.", name_.c_str());
      co_return false;
    }
    identity_.vendor = number(*about, kVendor);
    identity_.product = number(*about, kProduct);
    identity_.version = number(*about, kVersion);
    identity_.bus = ::HidBus::SPI;
    co_return true;
  }

  base::Async<bool> startKeyboard(rpc::DeviceManager::Client &manager, uint32_t parent) {
    auto descriptor = co_await ask(Device::kInformation, static_cast<uint8_t>(Device::kKeyboard),
                                   kGetDescriptor, {}, kLongestAnswer);
    hid::ReportMap reports;
    if (!descriptor) {
      base::logError("%s's keyboard did not describe itself.", name_.c_str());
      co_return false;
    }
    if (!reports.parse(descriptor->data(), descriptor->size())) {
      base::logError("%s's keyboard has a descriptor of %zu bytes that cannot be read.",
                     name_.c_str(), descriptor->size());
      co_return false;
    }
    auto size = descriptor->size();
    keyboard_.start(identity_, std::move(*descriptor), std::move(reports));
    if (!(co_await keyboard_.publish(manager, parent, name_ + "/keyboard"))) {
      co_return false;
    }
    base::logInfo("Took %s: Apple keyboard, %04x:%04x version %04x, %zu bytes of descriptor.",
                  name_.c_str(), identity_.vendor, identity_.product, identity_.version, size);
    co_return true;
  }

  base::Async<bool> startTouchpad(rpc::DeviceManager::Client &manager, uint32_t parent) {
    auto id = static_cast<uint8_t>(Device::kTouchpad);
    auto size = co_await ask(Device::kTouchpad, 0, kGetDimensions, {}, kLongestAnswer);
    auto dimensions = size ? readDimensions(*size) : std::nullopt;
    if (!dimensions) {
      base::logError("%s's touchpad did not say how large it is.", name_.c_str());
      co_return false;
    }
    std::vector<uint8_t> mode = {id, kTouchpadContacts};
    if (!(co_await ask(Device::kTouchpad, id, kSetTouchpadMode, mode,
                       static_cast<uint16_t>(mode.size())))) {
      base::logError("%s's touchpad did not take the mode that reports contacts.", name_.c_str());
      co_return false;
    }

    surface_.width = static_cast<uint32_t>(dimensions->right - dimensions->left + 1);
    surface_.height = static_cast<uint32_t>(dimensions->top - dimensions->bottom + 1);
    surface_.widthMicrometers = dimensions->widthMicrometers;
    surface_.heightMicrometers = dimensions->heightMicrometers;
    surface_.contacts = kContacts;
    surface_.clickpad = true;
    touches_.emplace(*dimensions);
    touchpad_.online = true;

    auto request = manager.publishRequest();
    request.setParent(parent);
    request.setName((name_ + "/touchpad").c_str());
    request.initIdentifiers(1).set(0, "apple:touchpad");
    request.setMessageRequester(0xffffffff);
    request.initPresents(1).set(0, "touchpad");
    auto published = co_await request.send();
    if (!published.ok()) {
      base::logError("Publishing %s's touchpad failed with %ld.", name_.c_str(),
                     static_cast<long>(published.status()));
      co_return false;
    }
    touchpadChild_ = published.results().getDeviceId();
    base::logInfo("Took %s: Apple touchpad, %ux%u over %u.%01ux%u.%01u mm.", name_.c_str(),
                  surface_.width, surface_.height, surface_.widthMicrometers / 1000,
                  (surface_.widthMicrometers / 100) % 10, surface_.heightMicrometers / 1000,
                  (surface_.heightMicrometers / 100) % 10);
    co_return true;
  }

  // Sends a request, and reads what the device has until that is the answer, which is known by its
  // type since not every answer has the request's identifier. Used only while the device is being
  // set up, before listen() reads it.
  base::Async<std::optional<std::vector<uint8_t>>>
  ask(Device channel, uint8_t device, uint16_t type, std::vector<uint8_t> body, uint16_t length) {
    for (unsigned attempt = 0; attempt < kRequestTries; ++attempt) {
      if (!(co_await send(channel, device, type, body, length))) {
        continue;
      }
      for (unsigned poll = 0; poll < kAnswerPolls; ++poll) {
        (void)co_await sleep(kAnswerInterval);
        Message message;
        if (((co_await receive(message)) == Assembler::Result::kMessage) && message.answer &&
            (message.type == type) && (message.channel == static_cast<uint8_t>(channel))) {
          co_return std::move(message.body);
        }
      }
    }
    co_return std::nullopt;
  }

  base::Async<bool> send(Device channel, uint8_t device, uint16_t type, std::vector<uint8_t> body,
                         uint16_t length) {
    auto packet = apple_spi_hid::request(channel, device, type, next_++, body, length);
    for (unsigned attempt = 0; attempt < kRequestTries; ++attempt) {
      auto transfer = spi_.transferRequest();
      transfer.setWrite(capnp::Data::Reader(packet.data(), packet.size()));
      transfer.setPause(kStatusPause);
      transfer.setReadCount(kAccepted.size());
      auto sent = co_await transfer.send();
      if (!sent.ok()) {
        co_return false;
      }
      auto status = sent.results().getRead();
      if (std::equal(status.begin(), status.end(), kAccepted.begin(), kAccepted.end())) {
        co_return true;
      }
      base::logDebug("%s refused request %04x.", name_.c_str(), type);
      (void)co_await sleep(kRefusedPause);
    }
    co_return false;
  }

  base::Async<Assembler::Result> receive(Message &message) {
    auto transfer = spi_.transferRequest();
    transfer.setReadCount(kPacketSize);
    auto received = co_await transfer.send();
    if (!received.ok() || (received.results().getRead().size() != kPacketSize)) {
      co_return Assembler::Result::kInvalid;
    }
    Packet packet;
    std::copy_n(received.results().getRead().begin(), kPacketSize, packet.begin());
    co_return assembler_.add(packet, message);
  }

  // The device asserts its interrupt while it has something to send, so each firing is one packet,
  // after which the pin is acknowledged and fires again if there is another.
  base::Task listen() {
    unsigned failures = 0;
    while (failures < kFailureLimit) {
      base::Awaitable fired(executor_, event_.handle(), drivers::kGpioFired | kSignalPeerClosed);
      if (((co_await fired) != SystemCallError::kSuccess) ||
          (fired.observed() & kSignalPeerClosed)) {
        base::logError("%s's interrupt has gone.", name_.c_str());
        break;
      }

      // Cleared before the pin is acknowledged, the only thing that lets it fire again.
      event_.signal(drivers::kGpioFired, 0);
      Message message;
      auto result = co_await receive(message);
      failures = (result == Assembler::Result::kInvalid) ? failures + 1 : 0;
      if (result == Assembler::Result::kInvalid) {
        base::logDebug("%s sent a damaged packet.", name_.c_str());
      } else if (result == Assembler::Result::kMessage) {
        take(message);
      }

      auto request = interrupt_->gpio.acknowledgeRequest();
      request.setPin(interrupt_->pin);
      if (!(co_await request.send()).ok()) {
        base::logError("%s could not acknowledge its interrupt.", name_.c_str());
        break;
      }
    }

    base::logError("%s is no longer read.", name_.c_str());
    failed_ = true;
    touchpad_.online = false;
    touchpad_.signal();
    keyboard_.left();
  }

  void take(const Message &message) {
    if (message.answer) {
      return;
    }
    auto arrived = now();
    if ((message.type == kKeyboardReport) && keyboard_.started()) {
      keyboard_.deliver(message.body.data(), message.body.size(), arrived);
    } else if ((message.type == kTouchpadReport) && touches_) {
      auto read = touches_->read(message.body);
      if (!read) {
        return;
      }
      hid::ContactFrame frame;
      frame.time = arrived;
      frame.button = read->button;
      for (const auto &touch : read->touches) {
        frame.contacts.push_back({touch.identifier, touch.x, touch.y, true, true});
      }
      for (const auto &touch : read->lifted) {
        frame.contacts.push_back({touch.identifier, touch.x, touch.y, false, true});
      }
      touchpad_.push(std::move(frame), arrived);
      touchpad_.signal();
    }
  }

  base::Async<bool> sleep(uint64_t microseconds) {
    auto timer = base::Timer::create();
    timer.setAfter(std::chrono::microseconds(microseconds));
    co_return co_await base::Awaitable(executor_, timer.handle()) == SystemCallError::kSuccess;
  }

  base::Executor &executor_;
  std::string name_;
  base::rpc::Client transport_;
  rpc::SpiDevice::Client spi_;

  std::unique_ptr<GpioPin> interrupt_;
  std::unique_ptr<GpioPin> enable_;
  base::Event event_;
  Assembler assembler_;
  uint8_t next_ = 0;
  bool online_ = false;
  bool failed_ = false;

  hid::Identity identity_;
  hid::Functions keyboard_;

  hid::ContactQueue touchpad_;
  hid::ContactSurface surface_;
  std::optional<TouchReader> touches_;
  hid::TouchpadService touchpadService_;
  std::vector<std::unique_ptr<rpc::Touchpad::Server>> touchpadCallers_;
  uint64_t touchpadChild_ = 0;
};

// Opening the device itself provides nothing, as with every bus. Opening the keyboard's `hid` name
// or the touchpad reaches them.
class Callers : public rpc::DeviceProvider::Service {
public:
  explicit Callers(std::vector<std::unique_ptr<AppleHidDevice>> &devices) : devices_(devices) {}

  base::rpc::Handled connect(ConnectContext context) override {
    auto child = context.params().getChild();
    if (!child) {
      held_.emplace_back(context.paramHandles.client.take());
      context.reply();
      co_return;
    }
    for (auto &device : devices_) {
      if (device->servesTouchpad(child)) {
        device->connectTouchpad(context.paramHandles.client.take());
        context.reply();
        co_return;
      }
      if (device->keyboard().publishedAs(child)) {
        (void)device->keyboard().connect(child, context.paramHandles.client.take());
        context.reply();
        co_return;
      }
    }
    context.fail(SystemCallError::kNotFound);
    co_return;
  }

private:
  std::vector<std::unique_ptr<AppleHidDevice>> &devices_;
  std::vector<base::Channel> held_;
};

class AppleSpiHid : public rpc::DriverProvider::Service {
public:
  explicit AppleSpiHid(base::Executor &executor) : executor_(executor), callers_(devices_) {}

  base::rpc::Handled bind(BindContext context) override {
    auto description = context.params().getDevice();
    std::string name = description.getName().cStr();
    base::Channel told = context.paramHandles.manager.take();
    if (!context.paramHandles.transport.valid() || !told.valid()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto pair = base::Channel::create();
    providers_.push_back(
        std::make_unique<rpc::DeviceProvider::Server>(executor_, std::move(pair.first), callers_));
    providers_.back()->start();
    context.handles.provider = std::move(pair.second);
    context.reply();

    devices_.push_back(
        std::make_unique<AppleHidDevice>(executor_, name, context.paramHandles.transport.take()));
    managers_.push_back(std::make_unique<Manager>(executor_, std::move(told)));
    executor_.spawn(run(*devices_.back(), *managers_.back(), description.getNode()));
    co_return;
  }

private:
  struct Manager {
    Manager(base::Executor &executor, base::Channel told)
        : transport(executor, std::move(told), rpc::DeviceManager::kInterfaceId),
          client(transport) {
      transport.start();
    }

    base::rpc::Client transport;
    rpc::DeviceManager::Client client;
  };

  // Reports `enumerated` at once, as every bus bind owes one and starting the device waits for the
  // drivers of its pins; publishing afterwards starts a binding pass of its own.
  base::Task run(AppleHidDevice &device, Manager &manager, uint32_t node) {
    co_await manager.client.enumeratedRequest().send();
    if (!(co_await device.start(manager.client, node))) {
      base::logError("%s could not be started.", device.name().c_str());
    }
  }

  base::Executor &executor_;
  std::vector<std::unique_ptr<AppleHidDevice>> devices_;
  Callers callers_;
  std::vector<std::unique_ptr<Manager>> managers_;
  std::vector<std::unique_ptr<rpc::DeviceProvider::Server>> providers_;
};

class Provider : public rpc::Provider::Service {
public:
  Provider(base::Executor &executor, AppleSpiHid &driver) : executor_(executor), driver_(driver) {}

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
  AppleSpiHid &driver_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace desktop::apple_spi_hid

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

  desktop::apple_spi_hid::AppleSpiHid driver(executor);
  desktop::apple_spi_hid::Provider answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
  server.start();
  executor.run();
  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}

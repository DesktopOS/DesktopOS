/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   PS/2 mouse driver
 *   Desktop Drivers
 **********************************************************/
#include "port.h"

#include <base/channel.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/rpc/server.h>
#include <cstdint>
#include <deque>
#include <device.capnp.h>
#include <device.rpc.h>
#include <memory>
#include <pointer.capnp.h>
#include <pointer.rpc.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <utility>
#include <vector>

namespace desktop::ps2 {
namespace {
constexpr size_t kBufferedEvents = 1024;
constexpr uint32_t kReadBatch = 64;
constexpr uint32_t kStreamBatch = 32;

// The Identify reply after its acknowledgement: one byte giving the protocol in use. Zero for the
// three-byte packet every pointer starts with, three once a wheel is enabled, four for the
// five-button variant. Keyboards reply 0xab and are declined.
constexpr uint32_t kIdentifyResponses = 1;
constexpr uint8_t kStandardIdentity = 0x00;
constexpr uint8_t kWheelIdentity = 0x03;
constexpr uint8_t kFiveButtonIdentity = 0x04;

// The Reset reply after its acknowledgement: the self test result and the device's identity.
constexpr uint32_t kResetResponses = 2;

// The magic sample-rate sequence. Setting these three rates in order asks a pointer whether it has
// a wheel; one with a wheel then answers Identify with three instead of zero, and one without is
// left at 80 samples per second.
constexpr uint8_t kWheelKnock[] = {200, 100, 80};

// Samples per second, and resolution in counts per millimeter as a power of two. Eight counts per
// millimeter is the long-standing PC default.
constexpr uint8_t kSampleRate = 100;
constexpr uint8_t kSetResolution = 0xe8;
constexpr uint8_t kResolutionEightCounts = 0x03;

// A packet's first byte. Bit 3 is always set, the only marker of a packet boundary, so a stream
// read mid-packet is resynchronized by dropping bytes until one with it arrives.
constexpr uint8_t kPacketLeft = 1u << 0;
constexpr uint8_t kPacketRight = 1u << 1;
constexpr uint8_t kPacketMiddle = 1u << 2;
constexpr uint8_t kPacketAlways = 1u << 3;
constexpr uint8_t kPacketSignX = 1u << 4;
constexpr uint8_t kPacketSignY = 1u << 5;
constexpr uint8_t kPacketOverflowX = 1u << 6;
constexpr uint8_t kPacketOverflowY = 1u << 7;

constexpr size_t kPacketBytes = 3;
constexpr size_t kWheelPacketBytes = 4;

// A four-byte packet's wheel field is four bits wide and signed. The upper bits carry the fourth
// and fifth buttons, which are not reported, since Button names only three.
constexpr uint8_t kWheelMask = 0x0f;
constexpr int32_t kWheelSignBit = 0x08;

struct BufferedEvent {
  ::Motion motion = ::Motion::NONE;
  int32_t x = 0;
  int32_t y = 0;
  ::Button button = ::Button::NONE;
  ::ButtonAction action = ::ButtonAction::RELEASE;
  int32_t scrollVertical = 0;
};

struct BoundDevice {
  explicit BoundDevice(base::Executor &executor) : port(executor) {}

  Port port;
  bool wheel = false;

  std::deque<BufferedEvent> events;
  base::Channel readyRead;
  base::Channel readyWrite;

  uint8_t packet[kWheelPacketBytes] = {};
  size_t filled = 0;
  uint8_t buttons = 0;

  std::unique_ptr<rpc::DeviceProvider::Server> providerServer;
  std::vector<std::unique_ptr<rpc::Pointer::Server>> callers;

  size_t packetSize() const { return wheel ? kWheelPacketBytes : kPacketBytes; }
};

void signalEvents(BoundDevice &device) {
  if (device.readyWrite.valid()) {
    device.readyWrite.write(nullptr, 0, nullptr, 0);
  }
}

void push(BoundDevice &device, const BufferedEvent &event) {
  if (device.events.size() == kBufferedEvents) {
    device.events.pop_front();
  }

  device.events.push_back(event);
}

// Converts one complete packet into reports.
//
// Motion and wheel go in the first report, and each changed button gets its own, as pointer.capnp
// requires: a packet changing two buttons produces two reports, with motion only in the first.
void accept(BoundDevice &device) {
  auto flags = device.packet[0];

  // An overflowed axis is a count too large for its byte, and its true value is unknown. Reported
  // as no movement rather than the truncated value, which would jump in an arbitrary direction.
  auto overflowed = (flags & (kPacketOverflowX | kPacketOverflowY)) != 0;

  int32_t x = device.packet[1];
  int32_t y = device.packet[2];
  if (flags & kPacketSignX) {
    x -= 0x100;
  }

  if (flags & kPacketSignY) {
    y -= 0x100;
  }

  int32_t scroll = 0;
  if (device.wheel) {
    scroll = device.packet[3] & kWheelMask;
    if (scroll & kWheelSignBit) {
      scroll -= 0x10;
    }
  }

  BufferedEvent report;
  if (!overflowed && (x || y)) {
    report.motion = ::Motion::RELATIVE;
    report.x = x;

    // The device counts upward away from the user while screens count downward, so the sign is
    // flipped here.
    report.y = -y;
  }

  // Positive away from the user, the opposite of the device: its wheel field is positive when
  // rolled toward the user.
  report.scrollVertical = -scroll;

  auto changed =
      static_cast<uint8_t>((flags ^ device.buttons) & (kPacketLeft | kPacketRight | kPacketMiddle));
  device.buttons = flags & (kPacketLeft | kPacketRight | kPacketMiddle);

  if (!changed) {
    if ((report.motion != ::Motion::NONE) || report.scrollVertical) {
      push(device, report);
    }

    return;
  }

  struct {
    uint8_t bit;
    ::Button button;
  } static constexpr kButtons[] = {
      {kPacketLeft, ::Button::LEFT},
      {kPacketRight, ::Button::RIGHT},
      {kPacketMiddle, ::Button::MIDDLE},
  };

  auto first = true;
  for (const auto &entry : kButtons) {
    if (!(changed & entry.bit)) {
      continue;
    }

    auto event = first ? report : BufferedEvent{};
    event.button = entry.button;
    event.action = (flags & entry.bit) ? ::ButtonAction::PRESS : ::ButtonAction::RELEASE;
    push(device, event);
    first = false;
  }
}

base::Task pump(BoundDevice &device) {
  for (;;) {
    auto bytes = co_await device.port.read(kStreamBatch);
    if (bytes.empty()) {
      co_return;
    }

    auto before = device.events.size();
    for (auto byte : bytes) {
      // Resynchronization, which only this marker bit allows. A stream starting mid-packet (as a
      // driver taking over an already-reporting device sees) is dropped a byte at a time until a
      // first byte arrives.
      if (!device.filled && !(byte & kPacketAlways)) {
        continue;
      }

      device.packet[device.filled++] = byte;
      if (device.filled == device.packetSize()) {
        accept(device);
        device.filled = 0;
      }
    }

    if (device.events.size() != before) {
      signalEvents(device);
    }
  }
}
// Releases the buttons held down, for a reader that would otherwise never hear of it: the device
// wakes from a suspend with every button up and reports nothing until one changes.
void releaseHeld(BoundDevice &device) {
  struct {
    uint8_t bit;
    ::Button button;
  } static constexpr kButtons[] = {
      {kPacketLeft, ::Button::LEFT},
      {kPacketRight, ::Button::RIGHT},
      {kPacketMiddle, ::Button::MIDDLE},
  };

  for (const auto &entry : kButtons) {
    if (device.buttons & entry.bit) {
      BufferedEvent event;
      event.button = entry.button;
      event.action = ::ButtonAction::RELEASE;
      push(device, event);
    }
  }

  device.buttons = 0;
  device.filled = 0;
  signalEvents(device);
}

// Enables the wheel if present, and returns whether it is. A device that does not understand the
// sequence acknowledges each rate and keeps sending three-byte packets, so failure here does not
// stop the device from being driven.
base::Async<bool> knock(BoundDevice &device) {
  for (auto rate : kWheelKnock) {
    if (!(co_await device.port.command(kSetSampleRate)) || !(co_await device.port.command(rate))) {
      co_return false;
    }
  }

  std::vector<uint8_t> identity;
  if (!(co_await device.port.command(kIdentify, kIdentifyResponses, &identity))) {
    co_return false;
  }

  co_return !identity.empty() &&
      ((identity.front() == kWheelIdentity) || (identity.front() == kFiveButtonIdentity));
}

// Reset, then the wheel, then the other settings, then enable reporting. Reset comes first since
// it restores defaults and would undo everything after it; reporting comes last since a reporting
// device can interleave packets with replies to later commands.
base::Async<bool> start(BoundDevice &device) {
  if (!(co_await device.port.reset(kResetResponses))) {
    co_return false;
  }

  device.wheel = co_await knock(device);

  if (!(co_await device.port.command(kSetResolution)) ||
      !(co_await device.port.command(kResolutionEightCounts)) ||
      !(co_await device.port.command(kSetSampleRate)) ||
      !(co_await device.port.command(kSampleRate))) {
    co_return false;
  }

  co_return co_await device.port.command(kEnableReporting);
}

} // namespace

class PointerService : public rpc::Pointer::Service {
public:
  PointerService(base::Executor &executor, BoundDevice &device)
      : executor_(executor), device_(device) {}

  base::rpc::Handled axes(AxesContext context) override {
    // A mouse reports distance moved, not position, so it has no range. The compositor decides what
    // the cursor does with it; see drivers/pointer.capnp.
    context.results().setAbsolute(false);
    context.results().setWidth(0);
    context.results().setHeight(0);
    context.reply();
    co_return;
  }

  base::rpc::Handled read(ReadContext context) override {
    auto wanted = context.params().getCount();
    if (!wanted) {
      context.results().initEvents(0);
      context.reply();
      co_return;
    }

    if (wanted > kReadBatch) {
      wanted = kReadBatch;
    }

    while (device_.events.empty()) {
      if (!device_.port.online()) {
        context.fail(SystemCallError::kCanceled);
        co_return;
      }

      auto status = co_await base::Awaitable(executor_, device_.readyRead.handle());
      if (status != SystemCallError::kSuccess) {
        context.fail(status);
        co_return;
      }

      size_t bytes = 0;
      size_t handles = 0;
      status = base::channelRead(device_.readyRead.handle(), nullptr, &bytes, nullptr, &handles);
      if ((status != SystemCallError::kSuccess) && (status != SystemCallError::kNotReady)) {
        context.fail(status);
        co_return;
      }
    }

    // Consume the signal for reports already present when this call began.
    size_t bytes = 0;
    size_t handles = 0;
    (void)base::channelRead(device_.readyRead.handle(), nullptr, &bytes, nullptr, &handles);

    auto count = wanted < device_.events.size() ? wanted : device_.events.size();
    auto events = context.results().initEvents(static_cast<unsigned>(count));
    for (size_t i = 0; i < count; ++i) {
      const auto &event = device_.events.front();
      events[i].setMotion(event.motion);
      events[i].setX(event.x);
      events[i].setY(event.y);
      events[i].setButton(event.button);
      events[i].setAction(event.action);
      events[i].setScrollVertical(event.scrollVertical);
      events[i].setScrollHorizontal(0);
      device_.events.pop_front();
    }

    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  BoundDevice &device_;
};

class PointerDeviceServer : public rpc::DeviceProvider::Service {
public:
  PointerDeviceServer(base::Executor &executor, BoundDevice &device)
      : executor_(executor), device_(device), service_(executor, device) {}

  base::rpc::Handled connect(ConnectContext context) override {
    if (!device_.port.online()) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }

    auto server = std::make_unique<rpc::Pointer::Server>(
        executor_, context.paramHandles.client.take(), service_);
    server->start();
    device_.callers.push_back(std::move(server));
    context.reply();
    co_return;
  }

  base::rpc::Handled detach(DetachContext context) override {
    device_.port.detach();
    signalEvents(device_);
    context.reply();
    co_return;
  }

  base::rpc::Handled suspend(SuspendContext context) override {
    releaseHeld(device_);
    context.reply();
    co_return;
  }

  // The device may have lost power and its settings with it, so it is set up again as bind did.
  base::rpc::Handled resume(ResumeContext context) override {
    if (device_.port.online() && !(co_await start(device_))) {
      base::logError("%s did not start again after waking.", device_.port.name().c_str());
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }
    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  BoundDevice &device_;
  PointerService service_;
};

class Ps2Mouse : public rpc::DriverProvider::Service {
public:
  explicit Ps2Mouse(base::Executor &executor) : executor_(executor) {}

  base::rpc::Handled bind(BindContext context) override {
    auto device = std::make_unique<BoundDevice>(executor_);
    std::string name = context.params().getDevice().getName().cStr();

    std::vector<uint8_t> identity;
    if (!(co_await device->port.open(name, context.paramHandles.transport.take(),
                                     kIdentifyResponses, identity))) {
      device->port.detach();
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    // A pointer is identified by what it reports itself as. The keyboard sharing these ports
    // answers 0xab and declines this driver's device list for the mirror-image reason.
    if (identity.empty() || !pointer(identity.front())) {
      device->port.detach();
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    if (!(co_await start(*device))) {
      device->port.detach();
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto signal = base::Channel::create();
    device->readyRead = std::move(signal.first);
    device->readyWrite = std::move(signal.second);

    executor_.spawn(pump(*device));
    auto pair = base::Channel::create();
    servers_.push_back(std::make_unique<PointerDeviceServer>(executor_, *device));
    device->providerServer = std::make_unique<rpc::DeviceProvider::Server>(
        executor_, std::move(pair.first), *servers_.back());
    device->providerServer->start();

    base::logInfo("Took %s: PS/2 pointer, %s.", name.c_str(),
                  device->wheel ? "three buttons and a wheel" : "three buttons");
    context.handles.provider = std::move(pair.second);
    devices_.push_back(std::move(device));
    context.reply();
    co_return;
  }

private:
  static bool pointer(uint8_t identity) {
    return (identity == kStandardIdentity) || (identity == kWheelIdentity) ||
           (identity == kFiveButtonIdentity);
  }

  base::Executor &executor_;
  std::vector<std::unique_ptr<BoundDevice>> devices_;
  std::vector<std::unique_ptr<PointerDeviceServer>> servers_;
};

class PointerProvider : public rpc::Provider::Service {
public:
  PointerProvider(base::Executor &executor, Ps2Mouse &driver)
      : executor_(executor), driver_(driver) {}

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
  Ps2Mouse &driver_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace desktop::ps2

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

  desktop::ps2::Ps2Mouse driver(executor);
  desktop::ps2::PointerProvider answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
  server.start();
  executor.run();
  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}

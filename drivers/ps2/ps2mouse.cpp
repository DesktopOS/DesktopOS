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

// What Identify answers past its acknowledgement. One byte, which is the protocol the device is
// speaking: zero for the three-byte packet every pointer starts in, three once it has been talked
// into sending a wheel, four for the five-button version of that. A keyboard answers 0xab here and
// is what this driver declines.
constexpr uint32_t kIdentifyResponses = 1;
constexpr uint8_t kStandardIdentity = 0x00;
constexpr uint8_t kWheelIdentity = 0x03;
constexpr uint8_t kFiveButtonIdentity = 0x04;

// What Reset answers past its acknowledgement: the self test result and the identity it volunteers.
constexpr uint32_t kResetResponses = 2;

// The sample rates that are not a sample rate. Setting these three in this order is how a pointer
// is asked whether it has a wheel; a device that has one answers the Identify that follows with
// three instead of zero, and one that has not is left at eighty samples a second.
constexpr uint8_t kWheelKnock[] = {200, 100, 80};

// Reports a second, and the resolution in counts per millimetre as a power of two. Eight counts is
// what a PC has used since the device was new.
constexpr uint8_t kSampleRate = 100;
constexpr uint8_t kSetResolution = 0xe8;
constexpr uint8_t kResolutionEightCounts = 0x03;

// The first byte of a packet. Bit three is always set, which is the only thing in a packet that
// says where a packet begins: a stream read part way through one is resynchronised by dropping
// bytes until one with it arrives.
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

// The wheel field of a four-byte packet is four bits wide and signed. The upper bits carry the
// fourth and fifth buttons, which this does not report: Button names three.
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

  base::Channel provider;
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

// One complete packet, turned into the reports it stands for.
//
// The motion and the wheel travel in the first, and each button that changed in one of its own,
// which is what pointer.capnp asks for: a report that changes two buttons at once is two of these
// and only the first carries the motion.
void accept(BoundDevice &device) {
  auto flags = device.packet[0];

  // An overflowed axis is a count the device could not fit in its byte, and there is no way to know
  // what it was. Reported as no movement rather than as the truncated number, which would be a jump
  // in whichever direction the low bits happened to hold.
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

    // The device counts upwards away from the user and a screen counts downwards, so the sign is
    // turned here rather than left for whoever draws a cursor to remember.
    report.y = -y;
  }

  // Positive away from the user, which is the opposite of what the device counts: its wheel field
  // is positive when the wheel is rolled towards the user.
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
      // Resynchronisation, and the only thing in the protocol that can do it. A stream that begins
      // part way through a packet -- which is what a driver taking over a device that was already
      // reporting sees -- is dropped a byte at a time until a first byte turns up.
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
} // namespace

class PointerService : public rpc::Pointer::Service {
public:
  PointerService(base::Executor &executor, BoundDevice &device)
      : executor_(executor), device_(device) {}

  base::rpc::Handled axes(AxesContext context) override {
    // A mouse says how far it moved and not where it is, so there is no range to report. What a
    // cursor does with that is the compositor's; see drivers/pointer.capnp.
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

    // The signal for reports that were already here when this call began.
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

    auto server =
        std::make_unique<rpc::Pointer::Server>(executor_, context.paramHandles.client, service_);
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
    if (!(co_await device->port.open(name, context.paramHandles.transport, kIdentifyResponses,
                                     identity))) {
      device->port.detach();
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    // What makes this a pointer is what it says it is. The keyboard that shares these ports answers
    // 0xab and declines this driver's list for the mirror of this reason.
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
    device->provider = std::move(pair.first);
    servers_.push_back(std::make_unique<PointerDeviceServer>(executor_, *device));
    device->providerServer = std::make_unique<rpc::DeviceProvider::Server>(
        executor_, device->provider.handle(), *servers_.back());
    device->providerServer->start();

    base::logInfo("Took %s: PS/2 pointer, %s.", name.c_str(),
                  device->wheel ? "three buttons and a wheel" : "three buttons");
    context.handles.provider = pair.second.release();
    devices_.push_back(std::move(device));
    context.reply();
    co_return;
  }

private:
  static bool pointer(uint8_t identity) {
    return (identity == kStandardIdentity) || (identity == kWheelIdentity) ||
           (identity == kFiveButtonIdentity);
  }

  // Reset, then the wheel, then the rest of the settings, then reporting. The reset is first
  // because it puts the device back to its own defaults and would undo everything after it, and
  // reporting is last because a device that has been told to report can interleave a packet with
  // the answer to whatever is asked next.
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

  // Asks for a wheel, and answers whether there is one. A device that does not understand the
  // question acknowledges each of the three rates and goes on reporting three-byte packets, so
  // failing this is not a failure to drive the device.
  base::Async<bool> knock(BoundDevice &device) {
    for (auto rate : kWheelKnock) {
      if (!(co_await device.port.command(kSetSampleRate)) ||
          !(co_await device.port.command(rate))) {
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
        executor_, context.paramHandles.client, driver_);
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
    desktop::base::logWarning("Not started as a service, so there is nothing to answer.");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("No port to run on.");
    return 1;
  }

  desktop::ps2::Ps2Mouse driver(executor);
  desktop::ps2::PointerProvider answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, provider, answering);
  server.start();
  executor.run();
  desktop::base::logError("The loop ended, which it should not have.");
  return 1;
}

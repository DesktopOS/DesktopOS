/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   PS/2 mouse driver
 *   Desktop Drivers
 **********************************************************/
#include "port.h"

#include <base/channel.h>
#include <base/clock.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/rpc/server.h>
#include <base/timer.h>
#include <base/waiters.h>
#include <chrono>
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
#include <string_view>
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

// How many times a device identified as a pointer is set up before it is given up on, and how long
// the first retry waits, in milliseconds; each later one waits twice as long as the last. A device
// can be briefly unable to answer: behind an 8042 that merges several pointing devices onto one
// auxiliary port, as the HP EliteBook 745 G6's does without multiplexing, a reset sent while the
// touchpad's HID-over-I2C side was being reset was acknowledged, then nothing came back for three
// seconds (2026-11-18).
constexpr unsigned kStartAttempts = 3;
constexpr uint64_t kFirstRetryDelay = 500;

// A device that resets itself, as one does when it is plugged in or its power returns, announces it
// unprompted with its self test result and identity, kSelfTestPassed then this. It is then not
// reporting, so it is set up again. One announced within this long after a setup finished is taken
// to be an echo of that setup's own reset rather than a new one.
constexpr uint8_t kResetIdentity = 0x00;
constexpr uint64_t kAnnouncementGrace = 250 * 1000;

// The magic sample-rate sequences. Setting the first three rates in order asks a pointer whether it
// has a wheel; one with a wheel then answers Identify with three instead of zero, and one without
// is left at 80 samples per second. The second asks a pointer with a wheel whether it has side
// buttons too, which one that does answers with four.
constexpr uint8_t kWheelKnock[] = {200, 100, 80};
constexpr uint8_t kFiveButtonKnock[] = {200, 200, 80};

// Samples per second, and resolution in counts per millimeter as a power of two. Eight counts per
// millimeter is the long-standing PC default.
constexpr uint8_t kSampleRate = 100;
constexpr uint8_t kSetResolution = 0xe8;
constexpr uint8_t kResolutionEightCounts = 0x03;
// Eight counts a millimeter, as Pointer.describe gives it.
constexpr uint32_t kCountsPerInch = 203;

// Synaptics touchpads answer queries encoded as four Set Resolution arguments, two bits apiece and
// the highest first, followed by Status Request, whose three bytes are then the answer; Set Scaling
// 1:1 first separates one query from the last. Identify, query 0, has 0x47 in its second byte,
// where an ordinary pointer reports its resolution. Linux's synaptics.c is the reference.
constexpr uint8_t kSetScaling = 0xe6;
constexpr uint8_t kStatusRequest = 0xe9;
constexpr uint32_t kStatusResponses = 3;
constexpr uint8_t kSynapticsIdentify = 0x00;
constexpr uint8_t kSynapticsCapabilities = 0x02;
constexpr uint8_t kSynapticsExtendedCapabilities0c = 0x0c;
constexpr uint8_t kSynapticsSignature = 0x47;

// In the capabilities: whether the rest are meaningful, and how many extended queries the pad
// answers, of which 0x0c is the fourth.
constexpr uint32_t kSynapticsCapabilitiesExtended = 1u << 23;
constexpr uint32_t kSynapticsExtendedQueriesShift = 20;
constexpr uint32_t kSynapticsExtendedQueriesMask = 0x7;

// In query 0x0c's answer: the pad can be reached over another bus, SMBus or HID over I2C, as well
// as PS/2 (SYN_CAP_INTERTOUCH).
constexpr uint32_t kSynapticsIntertouch = 1u << 14;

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

// A four-byte packet's wheel field is four bits wide and signed. In the five-button protocol the
// bits above it carry the fourth and fifth buttons, a mouse's side buttons.
constexpr uint8_t kWheelMask = 0x0f;
constexpr int32_t kWheelSignBit = 0x08;
constexpr uint8_t kPacketFourth = 1u << 4;
constexpr uint8_t kPacketFifth = 1u << 5;

// The buttons held, as the first byte's three bits and two of these for the side buttons.
constexpr uint8_t kHeldBack = 1u << 3;
constexpr uint8_t kHeldForward = 1u << 4;
constexpr uint8_t kHeldAll = kPacketLeft | kPacketRight | kPacketMiddle | kHeldBack | kHeldForward;

struct ButtonBit {
  uint8_t bit;
  ::Button button;
};
constexpr ButtonBit kButtonBits[] = {
    {kPacketLeft, ::Button::LEFT},     {kPacketRight, ::Button::RIGHT},
    {kPacketMiddle, ::Button::MIDDLE}, {kHeldBack, ::Button::BACK},
    {kHeldForward, ::Button::FORWARD},
};

struct BufferedEvent {
  ::Motion motion = ::Motion::NONE;
  int32_t x = 0;
  int32_t y = 0;
  ::Button button = ::Button::NONE;
  ::ButtonAction action = ::ButtonAction::RELEASE;
  int32_t scrollVertical = 0;

  // When the interrupt that brought its packet's first byte arrived; see pointer.capnp.
  uint64_t time = 0;
};

struct BoundDevice {
  explicit BoundDevice(base::Executor &executor)
      : port(executor), ready(executor), setting(executor) {}

  Port port;
  bool wheel = false;
  bool fiveButtons = false;

  // A pointing stick rather than a mouse; see bind.
  bool stick = false;

  std::deque<BufferedEvent> events;

  // Reads waiting for an event, woken when one is queued and when the port is detached.
  base::Waiters ready;

  uint8_t packet[kWheelPacketBytes] = {};
  size_t filled = 0;

  // When the first byte of the packet being filled arrived.
  uint64_t started = 0;

  // The buttons held, as kButtonBits has them.
  uint8_t buttons = 0;

  // Held while the device is being set up, which bind, resume and a reset the device announces can
  // each ask for, so that their commands are not interleaved.
  base::AsyncMutex setting;

  // When the last setup finished, in microseconds on the monotonic clock, as the stream's times
  // are.
  uint64_t configured = 0;

  std::unique_ptr<rpc::DeviceProvider::Server> providerServer;
  std::vector<std::unique_ptr<rpc::Pointer::Server>> callers;

  size_t packetSize() const { return wheel ? kWheelPacketBytes : kPacketBytes; }
};

void signalEvents(BoundDevice &device) { device.ready.notify(); }

void push(BoundDevice &device, const BufferedEvent &event) {
  if (device.events.size() == kBufferedEvents) {
    device.events.pop_front();
  }

  device.events.push_back(event);
  device.events.back().time = device.started;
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

  auto held = static_cast<uint8_t>(flags & (kPacketLeft | kPacketRight | kPacketMiddle));
  if (device.fiveButtons) {
    held |= (device.packet[3] & kPacketFourth) ? kHeldBack : 0;
    held |= (device.packet[3] & kPacketFifth) ? kHeldForward : 0;
  }
  auto changed = static_cast<uint8_t>((held ^ device.buttons) & kHeldAll);
  device.buttons = held;

  if (!changed) {
    if ((report.motion != ::Motion::NONE) || report.scrollVertical) {
      push(device, report);
    }

    return;
  }

  auto first = true;
  for (const auto &entry : kButtonBits) {
    if (!(changed & entry.bit)) {
      continue;
    }

    auto event = first ? report : BufferedEvent{};
    event.button = entry.button;
    event.action = (held & entry.bit) ? ::ButtonAction::PRESS : ::ButtonAction::RELEASE;
    push(device, event);
    first = false;
  }
}

void releaseHeld(BoundDevice &device);
base::Async<bool> start(BoundDevice &device);

// Microseconds on the monotonic clock, as the stream's times are.
uint64_t now() {
  return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                                   base::MonotonicClock::now().time_since_epoch())
                                   .count());
}

base::Task pump(BoundDevice &device) {
  for (;;) {
    auto received = co_await device.port.read(kStreamBatch);
    if (received.bytes.empty()) {
      co_return;
    }

    auto before = device.events.size();
    auto announced = false;
    for (size_t at = 0; at < received.bytes.size(); ++at) {
      auto byte = received.bytes[at];
      // Resynchronization, which only this marker bit allows. A stream starting mid-packet (as a
      // driver taking over an already-reporting device sees) is dropped a byte at a time until a
      // first byte arrives.
      if (!device.filled && !(byte & kPacketAlways)) {
        continue;
      }

      // The device announcing a reset of its own. Its first byte has the marker bit, so it begins
      // a packet, and a packet beginning with these two is taken as the announcement, as Linux's
      // psmouse takes it, although a real one could: the right button held, no sideways motion,
      // and an overflowing movement toward the user. What follows it in the batch predates the
      // setup and is dropped. A byte not yet stamped arrived just now.
      auto arrived = received.times[at] ? received.times[at] : now();
      if ((device.filled == 1) && (device.packet[0] == kSelfTestPassed) &&
          (byte == kResetIdentity) && (arrived > device.configured + kAnnouncementGrace)) {
        device.filled = 0;
        announced = true;
        break;
      }

      if (!device.filled) {
        device.started = received.times[at];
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

    if (announced) {
      base::logInfo("%s reset itself; setting it up again.", device.port.name().c_str());
      releaseHeld(device);
      if (!(co_await start(device))) {
        base::logError("%s did not start again after resetting itself.",
                       device.port.name().c_str());
      }
    }
  }
}
// Releases the buttons held down, for a reader that would otherwise never hear of it: the device
// wakes from a suspend with every button up and reports nothing until one changes.
void releaseHeld(BoundDevice &device) {
  for (const auto &entry : kButtonBits) {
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

// Sets the rates of a magic sequence, then returns the identity the device answers with, or the
// standard one if it answers nothing. A device that does not understand the sequence acknowledges
// each rate and keeps sending three-byte packets, so failure here does not stop the device from
// being driven.
template <size_t N> base::Async<uint8_t> knock(BoundDevice &device, const uint8_t (&rates)[N]) {
  for (auto rate : rates) {
    if (!(co_await device.port.command(kSetSampleRate)) || !(co_await device.port.command(rate))) {
      co_return kStandardIdentity;
    }
  }

  std::vector<uint8_t> identity;
  if (!(co_await device.port.command(kIdentify, kIdentifyResponses, &identity)) ||
      identity.empty()) {
    co_return kStandardIdentity;
  }
  co_return identity.front();
}

// Sends Synaptics query `query` and gives its three-byte answer as one number, the first byte
// highest. False if any step went unanswered.
base::Async<bool> synapticsQuery(Port &port, uint8_t query, bool separate, uint32_t &answer) {
  if (separate && !(co_await port.command(kSetScaling))) {
    co_return false;
  }

  for (int shift = 6; shift >= 0; shift -= 2) {
    if (!(co_await port.command(kSetResolution)) ||
        !(co_await port.command(static_cast<uint8_t>((query >> shift) & 3)))) {
      co_return false;
    }
  }

  std::vector<uint8_t> bytes;
  if (!(co_await port.command(kStatusRequest, kStatusResponses, &bytes)) ||
      (bytes.size() != kStatusResponses)) {
    co_return false;
  }

  answer = (uint32_t{bytes[0]} << 16) | (uint32_t{bytes[1]} << 8) | bytes[2];
  co_return true;
}

// What Synaptics' Identify query says a pointer is. Identify is sent as Linux's synaptics_detect
// sends it, to every pointer, and an ordinary pointer answers it with its status.
enum class Synaptics {
  kNot,
  kTouchpad,
  // A Synaptics touchpad that says it can be reached over another bus as well as this one. Its
  // driver there, HID over I2C on the HP EliteBook 745 G6, drives it as a touchpad; this one could
  // drive it only as a mouse, which on that laptop it then stops answering after a resume.
  kReachedElsewhere,
};

base::Async<Synaptics> synaptics(Port &port) {
  uint32_t answer = 0;
  if (!(co_await synapticsQuery(port, kSynapticsIdentify, false, answer)) ||
      (((answer >> 8) & 0xff) != kSynapticsSignature)) {
    co_return Synaptics::kNot;
  }

  uint32_t capabilities = 0;
  if (!(co_await synapticsQuery(port, kSynapticsCapabilities, true, capabilities)) ||
      !(capabilities & kSynapticsCapabilitiesExtended) ||
      (((capabilities >> kSynapticsExtendedQueriesShift) & kSynapticsExtendedQueriesMask) < 4)) {
    co_return Synaptics::kTouchpad;
  }

  uint32_t extended = 0;
  co_return (co_await synapticsQuery(port, kSynapticsExtendedCapabilities0c, true, extended)) &&
          (extended & kSynapticsIntertouch)
      ? Synaptics::kReachedElsewhere
      : Synaptics::kTouchpad;
}

// Reset, then the wheel, then the other settings, then enable reporting. Reset comes first since
// it restores defaults and would undo everything after it; reporting comes last since a reporting
// device can interleave packets with replies to later commands. Set Defaults would restore them
// without a self test, but the stick behind the HP EliteBook 745 G6's merged auxiliary port never
// answered it.
base::Async<bool> configure(BoundDevice &device) {
  if (!(co_await device.port.reset(kResetResponses))) {
    co_return false;
  }

  // The side buttons are asked for only once the wheel is on, as the five-button protocol extends
  // the wheel's.
  auto identity = co_await knock(device, kWheelKnock);
  device.wheel = identity == kWheelIdentity || identity == kFiveButtonIdentity;
  device.fiveButtons = identity == kFiveButtonIdentity;
  if (identity == kWheelIdentity) {
    device.fiveButtons = co_await knock(device, kFiveButtonKnock) == kFiveButtonIdentity;
  }

  if (!(co_await device.port.command(kSetResolution)) ||
      !(co_await device.port.command(kResolutionEightCounts)) ||
      !(co_await device.port.command(kSetSampleRate)) ||
      !(co_await device.port.command(kSampleRate))) {
    co_return false;
  }

  co_return co_await device.port.command(kEnableReporting);
}

// Sets the device up, starting again from its reset after a pause if a step fails, kStartAttempts
// times at most.
base::Async<bool> start(BoundDevice &device) {
  auto held = co_await device.setting.lock();
  auto delay = kFirstRetryDelay;
  for (unsigned attempt = 1; attempt <= kStartAttempts; ++attempt) {
    if (attempt > 1) {
      auto timer = base::Timer::create();
      timer.setAfter(std::chrono::milliseconds(delay));
      (void)co_await base::Awaitable(device.port.executor(), timer.handle());
      delay *= 2;
    }

    if (co_await configure(device)) {
      device.configured = now();
      if (attempt > 1) {
        base::logInfo("%s started on attempt %u.", device.port.name().c_str(), attempt);
      }
      co_return true;
    }

    if (!device.port.online()) {
      co_return false;
    }

    base::logWarning("%s did not start on attempt %u: %s.", device.port.name().c_str(), attempt,
                     device.port.failure().c_str());
  }

  co_return false;
}

} // namespace

class PointerService : public rpc::Pointer::Service {
public:
  explicit PointerService(BoundDevice &device) : device_(device) {}

  // A mouse reports distance moved, not position, so it has no range; the compositor decides what
  // the cursor does with it (drivers/pointer.capnp). A mouse counts at the resolution configure
  // sets, eight times a millimeter, while a stick's counts measure how hard it is pushed.
  base::rpc::Handled describe(DescribeContext context) override {
    auto stick = device_.stick;
    context.results().setKind(stick ? ::PointerKind::POINTING_STICK : ::PointerKind::MOUSE);
    context.results().setIdentity(stick ? "ps2:pointingStick" : "ps2:mouse");
    context.results().setName(stick ? "Pointing stick" : "PS/2 mouse");
    context.results().setWidth(0);
    context.results().setHeight(0);
    context.results().setCountsPerInch(stick ? 0 : kCountsPerInch);
    context.results().setWheel(device_.wheel);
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

      co_await device_.ready;
    }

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
      events[i].setTime(event.time);
      device_.events.pop_front();
    }

    context.reply();
    co_return;
  }

private:
  BoundDevice &device_;
};

class PointerDeviceServer : public rpc::DeviceProvider::Service {
public:
  PointerDeviceServer(base::Executor &executor, BoundDevice &device)
      : executor_(executor), device_(device), service_(device) {}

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
    context.results().setWake(::Wake::NEVER);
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

    // Only on a port of its own, one of a multiplexing controller's: a merged port may also carry
    // a pointing stick, which this driver is the only one to drive.
    //
    // Such a port is a laptop's, and whatever is on it besides a touchpad is taken for the stick
    // between its keys, since nothing the stick answers need say so: Linux, which tries
    // TrackPoint's queries as well as Synaptics', calls the HP EliteBook 745 G6's a generic mouse.
    // A mouse plugged into a dock's PS/2 port, rare now, would be taken for one too.
    auto own = false;
    for (auto identifier : context.params().getDevice().getIdentifiers()) {
      own = own || std::string_view(identifier.cStr()).starts_with("ps2:aux");
    }
    if (own) {
      auto found = co_await synaptics(device->port);
      if (found == Synaptics::kReachedElsewhere) {
        base::logInfo("%s is a Synaptics touchpad that is also reached over another bus; leaving "
                      "it to that bus's driver.",
                      name.c_str());
        device->port.detach();
        context.fail(SystemCallError::kNotFound);
        co_return;
      }
      device->stick = found == Synaptics::kNot;
    }

    if (!(co_await start(*device))) {
      base::logError("%s is a pointer that did not start.", name.c_str());
      device->port.detach();
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    executor_.spawn(pump(*device));
    auto pair = base::Channel::create();
    servers_.push_back(std::make_unique<PointerDeviceServer>(executor_, *device));
    device->providerServer = std::make_unique<rpc::DeviceProvider::Server>(
        executor_, std::move(pair.first), *servers_.back());
    device->providerServer->start();

    base::logInfo("Took %s: PS/2 %s, %s.", name.c_str(),
                  device->stick ? "pointing stick" : "pointer",
                  device->fiveButtons ? "five buttons and a wheel"
                  : device->wheel     ? "three buttons and a wheel"
                                      : "three buttons");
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

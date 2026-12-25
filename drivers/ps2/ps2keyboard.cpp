/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   PS/2 keyboard driver
 *   Desktop Drivers
 **********************************************************/
#include "port.h"

#include <array>
#include <base/channel.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/rpc/server.h>
#include <base/waiters.h>
#include <cstdint>
#include <deque>
#include <device.capnp.h>
#include <device.rpc.h>
#include <keyboard.capnp.h>
#include <keyboard.rpc.h>
#include <memory>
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

// The Identify reply after its acknowledgement, and the byte a keyboard's reply starts with. Every
// MF2 keyboard replies 0xab followed by a model byte, which is not read: what matters is that it is
// a keyboard, not the pointer on the other port.
constexpr uint32_t kIdentifyResponses = 2;
constexpr uint8_t kKeyboardIdentity = 0xab;

// The Reset reply after its acknowledgement: only the self test result.
constexpr uint32_t kResetResponses = 1;

// Scan code set 2, which the keyboard is asked to use and the controller translates into set 1,
// which this file decodes.
constexpr uint8_t kScanCodeSet2 = 0x02;

// Set LEDs, whose parameter byte holds Scroll Lock, Num Lock and Caps Lock in its low three bits.
constexpr uint8_t kSetLights = 0xed;
constexpr uint8_t kCapsLockLight = 0x04;

// Set 1, as the controller's translation produces it. A make code is the code; a break is the same
// code with the top bit set; 0xe0 prefixes keys added after the original layout.
constexpr uint8_t kBreak = 0x80;
constexpr uint8_t kExtended = 0xe0;

// Pause, the one key that sends a sequence rather than a code: 0xe1 then two more bytes, twice,
// all on the press and nothing on the release. The prefix reports a press and a release at once,
// and the rest is counted and dropped.
constexpr uint8_t kPausePrefix = 0xe1;
constexpr unsigned kPauseBytes = 5;

// Print Screen, and the editing keys while Num Lock's light is on or Shift is held, wrap their
// extended code in extended shift codes, which would otherwise look like shift presses. They are
// dropped.
constexpr uint8_t kFakeLeftShift = 0x2a;
constexpr uint8_t kFakeRightShift = 0x36;

// The HP EliteBook 745 G6's wireless key sends this extended code as well as raising the firmware's
// wireless button, which the wireless service acts on (services/acpi/acpi.md), so it is dropped
// without the log line an unknown code gets.
constexpr uint8_t kWirelessKey = 0x78;

constexpr size_t kCodeCount = 0x80;

// The set 1 codes, which stay inside the driver; callers see the transport-independent Key enum
// from keyboard.capnp. Codes not named here have no Key and are dropped rather than misreported.
::Key translateCode(uint8_t code) {
  switch (code) {
  case 0x01:
    return ::Key::ESCAPE;
  case 0x02:
    return ::Key::DIGIT1;
  case 0x03:
    return ::Key::DIGIT2;
  case 0x04:
    return ::Key::DIGIT3;
  case 0x05:
    return ::Key::DIGIT4;
  case 0x06:
    return ::Key::DIGIT5;
  case 0x07:
    return ::Key::DIGIT6;
  case 0x08:
    return ::Key::DIGIT7;
  case 0x09:
    return ::Key::DIGIT8;
  case 0x0a:
    return ::Key::DIGIT9;
  case 0x0b:
    return ::Key::DIGIT0;
  case 0x0c:
    return ::Key::MINUS;
  case 0x0d:
    return ::Key::EQUAL;
  case 0x0e:
    return ::Key::BACKSPACE;
  case 0x0f:
    return ::Key::TAB;
  case 0x10:
    return ::Key::Q;
  case 0x11:
    return ::Key::W;
  case 0x12:
    return ::Key::E;
  case 0x13:
    return ::Key::R;
  case 0x14:
    return ::Key::T;
  case 0x15:
    return ::Key::Y;
  case 0x16:
    return ::Key::U;
  case 0x17:
    return ::Key::I;
  case 0x18:
    return ::Key::O;
  case 0x19:
    return ::Key::P;
  case 0x1a:
    return ::Key::LEFT_BRACKET;
  case 0x1b:
    return ::Key::RIGHT_BRACKET;
  case 0x1c:
    return ::Key::ENTER;
  case 0x1d:
    return ::Key::LEFT_CONTROL;
  case 0x1e:
    return ::Key::A;
  case 0x1f:
    return ::Key::S;
  case 0x20:
    return ::Key::D;
  case 0x21:
    return ::Key::F;
  case 0x22:
    return ::Key::G;
  case 0x23:
    return ::Key::H;
  case 0x24:
    return ::Key::J;
  case 0x25:
    return ::Key::K;
  case 0x26:
    return ::Key::L;
  case 0x27:
    return ::Key::SEMICOLON;
  case 0x28:
    return ::Key::APOSTROPHE;
  case 0x29:
    return ::Key::GRAVE;
  case 0x2a:
    return ::Key::LEFT_SHIFT;
  case 0x2b:
    return ::Key::BACKSLASH;
  case 0x2c:
    return ::Key::Z;
  case 0x2d:
    return ::Key::X;
  case 0x2e:
    return ::Key::C;
  case 0x2f:
    return ::Key::V;
  case 0x30:
    return ::Key::B;
  case 0x31:
    return ::Key::N;
  case 0x32:
    return ::Key::M;
  case 0x33:
    return ::Key::COMMA;
  case 0x34:
    return ::Key::PERIOD;
  case 0x35:
    return ::Key::SLASH;
  case 0x36:
    return ::Key::RIGHT_SHIFT;
  case 0x38:
    return ::Key::LEFT_ALT;
  case 0x39:
    return ::Key::SPACE;
  case 0x3a:
    return ::Key::CAPS_LOCK;
  case 0x37:
    return ::Key::KP_MULTIPLY;
  case 0x45:
    return ::Key::NUM_LOCK;
  case 0x46:
    return ::Key::SCROLL_LOCK;
  case 0x47:
    return ::Key::KP7;
  case 0x48:
    return ::Key::KP8;
  case 0x49:
    return ::Key::KP9;
  case 0x4a:
    return ::Key::KP_SUBTRACT;
  case 0x4b:
    return ::Key::KP4;
  case 0x4c:
    return ::Key::KP5;
  case 0x4d:
    return ::Key::KP6;
  case 0x4e:
    return ::Key::KP_ADD;
  case 0x4f:
    return ::Key::KP1;
  case 0x50:
    return ::Key::KP2;
  case 0x51:
    return ::Key::KP3;
  case 0x52:
    return ::Key::KP0;
  case 0x53:
    return ::Key::KP_DECIMAL;
  // SysRq: Print Screen pressed with Alt.
  case 0x54:
    return ::Key::PRINT_SCREEN;
  case 0x57:
    return ::Key::F11;
  case 0x58:
    return ::Key::F12;
  case 0x76:
    return ::Key::F24;
  default:
    // F1 to F10 and F13 to F23 are each consecutive in both. A laptop's Copilot key sends F23,
    // with Super and Shift.
    if (code >= 0x3b && code <= 0x44) {
      return static_cast<::Key>(static_cast<uint16_t>(::Key::F1) + (code - 0x3b));
    }
    if (code >= 0x64 && code <= 0x6e) {
      return static_cast<::Key>(static_cast<uint16_t>(::Key::F13) + (code - 0x64));
    }
    return ::Key::UNKNOWN;
  }
}

// Codes following the 0xe0 prefix: the duplicated editing block and arrow keys, the right-hand
// modifiers, whose unprefixed codes are the left-hand ones, and laptop keys outside the standard
// set.
::Key translateExtendedCode(uint8_t code) {
  switch (code) {
  // HP EliteBooks' microphone mute key, a code no standard key uses.
  case 0x01:
    return ::Key::MICROPHONE_MUTE;
  // The HP EliteBook 745 G6's brightness keys in its default action-key mode; with Fn they send
  // plain F3 and F4 (0x3d and 0x3e). No standard key uses either code.
  case 0x12:
    return ::Key::BRIGHTNESS_DOWN;
  case 0x17:
    return ::Key::BRIGHTNESS_UP;
  case 0x1c:
    return ::Key::KP_ENTER;
  case 0x1d:
    return ::Key::RIGHT_CONTROL;
  // Standard extended multimedia codes, each with a break that has the top bit set.
  case 0x10:
    return ::Key::MEDIA_PREVIOUS;
  case 0x19:
    return ::Key::MEDIA_NEXT;
  case 0x22:
    return ::Key::MEDIA_PLAY_PAUSE;
  case 0x24:
    return ::Key::MEDIA_STOP;
  case 0x20:
    return ::Key::VOLUME_MUTE;
  case 0x2e:
    return ::Key::VOLUME_DOWN;
  case 0x30:
    return ::Key::VOLUME_UP;
  case 0x35:
    return ::Key::KP_DIVIDE;
  // Print Screen, inside the extended shift codes dropped as kFakeLeftShift and kFakeRightShift.
  case 0x37:
    return ::Key::PRINT_SCREEN;
  case 0x38:
    return ::Key::RIGHT_ALT;
  // Break: Pause pressed with Control, which unlike Pause has a release.
  case 0x46:
    return ::Key::PAUSE;
  case 0x47:
    return ::Key::HOME;
  case 0x48:
    return ::Key::UP;
  case 0x49:
    return ::Key::PAGE_UP;
  case 0x4b:
    return ::Key::LEFT;
  case 0x4d:
    return ::Key::RIGHT;
  case 0x4f:
    return ::Key::END;
  case 0x50:
    return ::Key::DOWN;
  case 0x51:
    return ::Key::PAGE_DOWN;
  case 0x52:
    return ::Key::INSERT;
  case 0x53:
    return ::Key::DELETE;
  case 0x5b:
    return ::Key::LEFT_SUPER;
  case 0x5c:
    return ::Key::RIGHT_SUPER;
  case 0x5d:
    return ::Key::MENU;
  default:
    return ::Key::UNKNOWN;
  }
}

struct BufferedEvent {
  ::Key key;
  ::KeyAction action;

  // When the interrupt that brought its first byte arrived; see keyboard.capnp.
  uint64_t time;
};

struct BoundDevice {
  explicit BoundDevice(base::Executor &executor)
      : port(executor), sequence(executor), ready(executor) {}

  Port port;

  // Held across a sequence of commands, so starting the keyboard and setting its lights do not
  // interleave their bytes.
  base::AsyncMutex sequence;

  // The Caps Lock light as the compositor last asked, set again after a reset.
  bool capsLock = false;
  std::deque<BufferedEvent> events;

  // Reads waiting for an event, woken when one is queued and when the port is detached.
  base::Waiters ready;

  // Which codes are held, so a make for a key already down is reported as a repeat. PS/2 keyboards
  // generate their own typematic repeat (unlike HID, where the driver must), distinguishable from a
  // new press only by the absence of an intervening break. Extended codes have their own table,
  // since 0xe0 0x1d and 0x1d are different keys.
  std::array<bool, kCodeCount> down = {};
  std::array<bool, kCodeCount> extendedDown = {};

  // Codes with no key that have been logged, so a laptop's own keys can be identified from the
  // log without a line for every press.
  std::array<bool, kCodeCount> unnamed = {};
  std::array<bool, kCodeCount> extendedUnnamed = {};

  // How many bytes of a sequence remain to be dropped, and whether the last byte was 0xe0.
  unsigned skip = 0;
  bool extended = false;

  // When the first byte of the sequence being read arrived, which its key's event carries.
  uint64_t started = 0;

  std::unique_ptr<rpc::DeviceProvider::Server> providerServer;
  std::vector<std::unique_ptr<rpc::Keyboard::Server>> callers;
};

void signalEvents(BoundDevice &device) { device.ready.notify(); }

void queue(BoundDevice &device, ::Key key, ::KeyAction action) {
  if (device.events.size() == kBufferedEvents) {
    device.events.pop_front();
  }

  device.events.push_back({key, action, device.started});
}

// Interprets one byte of the stream, which arrived at `time`.
void accept(BoundDevice &device, uint8_t byte, uint64_t time) {
  if (!device.skip && !device.extended) {
    device.started = time;
  }

  if (device.skip) {
    --device.skip;
    device.extended = false;
    return;
  }

  if (byte == kPausePrefix) {
    device.skip = kPauseBytes;
    device.extended = false;
    queue(device, ::Key::PAUSE, ::KeyAction::PRESS);
    queue(device, ::Key::PAUSE, ::KeyAction::RELEASE);
    return;
  }

  if (byte == kExtended) {
    device.extended = true;
    return;
  }

  auto extended = device.extended;
  device.extended = false;

  auto released = (byte & kBreak) != 0;
  auto code = static_cast<uint8_t>(byte & ~kBreak);

  // Print Screen's wrapper codes: an extended shift on either side of the real code.
  if (extended && ((code == kFakeLeftShift) || (code == kFakeRightShift))) {
    return;
  }
  if (extended && (code == kWirelessKey)) {
    return;
  }

  auto key = extended ? translateExtendedCode(code) : translateCode(code);
  if (key == ::Key::UNKNOWN) {
    auto &logged = extended ? device.extendedUnnamed[code] : device.unnamed[code];
    if (!released && !logged) {
      logged = true;
      base::logInfo("No key is known for code %s%02x.", extended ? "e0 " : "", code);
    }
    return;
  }

  auto &held = extended ? device.extendedDown[code] : device.down[code];
  auto action = ::KeyAction::PRESS;
  if (released) {
    held = false;
    action = ::KeyAction::RELEASE;
  } else {
    action = held ? ::KeyAction::REPEAT : ::KeyAction::PRESS;
    held = true;
  }

  queue(device, key, action);
}

base::Task pump(BoundDevice &device) {
  for (;;) {
    auto received = co_await device.port.read(kStreamBatch);
    if (received.bytes.empty()) {
      co_return;
    }

    auto before = device.events.size();
    for (size_t at = 0; at < received.bytes.size(); ++at) {
      accept(device, received.bytes[at], received.times[at]);
    }

    if (device.events.size() != before) {
      signalEvents(device);
    }
  }
}
// Releases every key held down, for a reader that would otherwise never hear of it: a keyboard that
// was suspended or reset takes every key as up and sends no break codes for the ones it forgot.
// Returns how many were.
unsigned releaseHeld(BoundDevice &device) {
  unsigned released = 0;
  for (unsigned code = 0; code < kCodeCount; ++code) {
    for (auto extended : {false, true}) {
      auto &held = extended ? device.extendedDown[code] : device.down[code];
      if (!held) {
        continue;
      }

      held = false;
      ++released;
      auto key = extended ? translateExtendedCode(static_cast<uint8_t>(code))
                          : translateCode(static_cast<uint8_t>(code));
      if (device.events.size() == kBufferedEvents) {
        device.events.pop_front();
      }
      device.events.push_back({key, ::KeyAction::RELEASE, 0});
    }
  }

  device.skip = 0;
  device.extended = false;
  signalEvents(device);
  return released;
}

// Set LEDs and its parameter. Sent while the keyboard reports, unlike the commands start sends: the
// controller takes only an acknowledgement as a command's first reply byte and passes a key that
// arrives first to the stream (drivers/i8042).
base::Async<bool> light(BoundDevice &device) {
  co_return (co_await device.port.command(kSetLights)) &&
      (co_await device.port.command(device.capsLock ? kCapsLockLight : 0));
}

// Reset, then the scan code set, then enable reporting. Reset comes first since it restores
// defaults and would undo the set; reporting comes last since a reporting device can interleave
// keys with replies to later commands. A reset puts the lights out, so they are set again after.
//
// The key that woke the machine is pressed before the reset and usually let go during it. Unless
// its release is reported here it stays held: a Control, Alt or Shift then keeps the compositor
// from matching any Super shortcut until that key is pressed again.
base::Async<bool> start(BoundDevice &device) {
  auto held = co_await device.sequence.lock();
  if (!(co_await device.port.reset(kResetResponses))) {
    co_return false;
  }
  if (auto released = releaseHeld(device)) {
    base::logInfo("%s was reset with %u key(s) down, which are taken as released.",
                  device.port.name().c_str(), released);
  }

  // Set 2, which the controller translates into set 1. Requested explicitly though it is the
  // reset default, since a keyboard in another set would send codes decoded as the wrong keys.
  if (!(co_await device.port.command(kSetScanCodeSet)) ||
      !(co_await device.port.command(kScanCodeSet2))) {
    co_return false;
  }

  if (!(co_await device.port.command(kEnableReporting))) {
    co_return false;
  }
  if (device.capsLock && !(co_await light(device))) {
    base::logWarning("%s would not light Caps Lock: %s.", device.port.name().c_str(),
                     device.port.failure().c_str());
  }
  co_return true;
}
} // namespace

class KeyboardService : public rpc::Keyboard::Service {
public:
  explicit KeyboardService(BoundDevice &device) : device_(device) {}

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
      events[i].setKey(device_.events.front().key);
      events[i].setAction(device_.events.front().action);
      events[i].setTime(device_.events.front().time);
      device_.events.pop_front();
    }

    context.reply();
    co_return;
  }

  base::rpc::Handled setLights(SetLightsContext context) override {
    device_.capsLock = context.params().getCapsLock();
    auto held = co_await device_.sequence.lock();
    if (!(co_await light(device_))) {
      base::logWarning("%s would not take its lights: %s.", device_.port.name().c_str(),
                       device_.port.failure().c_str());
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }
    context.reply();
    co_return;
  }

private:
  BoundDevice &device_;
};

class KeyboardDeviceServer : public rpc::DeviceProvider::Service {
public:
  KeyboardDeviceServer(base::Executor &executor, BoundDevice &device)
      : executor_(executor), device_(device), service_(device) {}

  base::rpc::Handled connect(ConnectContext context) override {
    if (!device_.port.online()) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }

    auto server = std::make_unique<rpc::Keyboard::Server>(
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
    context.results().setWake(::Wake::WAKE);
    context.reply();
    co_return;
  }

  // The keyboard may have lost power and its scan code set with it, so it is set up again as bind
  // did.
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
  KeyboardService service_;
};

class Ps2Keyboard : public rpc::DriverProvider::Service {
public:
  explicit Ps2Keyboard(base::Executor &executor) : executor_(executor) {}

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

    // A keyboard is identified by what it reports itself as. The pointer on the other port sends a
    // different byte and declines this driver's device list for the mirror-image reason.
    if (identity.empty() || (identity.front() != kKeyboardIdentity)) {
      device->port.detach();
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    if (!(co_await start(*device))) {
      device->port.detach();
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    executor_.spawn(pump(*device));
    auto pair = base::Channel::create();
    servers_.push_back(std::make_unique<KeyboardDeviceServer>(executor_, *device));
    device->providerServer = std::make_unique<rpc::DeviceProvider::Server>(
        executor_, std::move(pair.first), *servers_.back());
    device->providerServer->start();

    base::logInfo("Took %s: PS/2 keyboard %02x %02x.", name.c_str(), identity[0],
                  identity.size() > 1 ? identity[1] : 0);
    context.handles.provider = std::move(pair.second);
    devices_.push_back(std::move(device));
    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  std::vector<std::unique_ptr<BoundDevice>> devices_;
  std::vector<std::unique_ptr<KeyboardDeviceServer>> servers_;
};

class KeyboardProvider : public rpc::Provider::Service {
public:
  KeyboardProvider(base::Executor &executor, Ps2Keyboard &driver)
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
  Ps2Keyboard &driver_;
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

  desktop::ps2::Ps2Keyboard driver(executor);
  desktop::ps2::KeyboardProvider answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
  server.start();
  executor.run();
  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}

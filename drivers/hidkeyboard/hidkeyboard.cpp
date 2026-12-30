/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   HID keyboard driver
 *   Desktop Drivers
 **********************************************************/
#include "../hid/keyboard.h"
#include "../hid/wake.h"

#include <algorithm>
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/system/time.h>
#include <base/timer.h>
#include <base/waiters.h>
#include <cstdint>
#include <deque>
#include <device.capnp.h>
#include <device.rpc.h>
#include <hid.capnp.h>
#include <hid.rpc.h>
#include <keyboard.capnp.h>
#include <keyboard.rpc.h>
#include <map>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <utility>
#include <vector>

// A class driver for the keyboard and consumer control collections of HID devices any transport
// publishes: USB's, I2C's and Bluetooth's alike. A keyboard usually sends its volume, brightness
// and media keys, and a knob's turns, through a consumer control collection, which is a function of
// its own and so a keyboard of its own here. See drivers/i2c.md#hid-devices.
namespace desktop::hid_keyboard {
namespace {
constexpr size_t kBufferedEvents = 1024;
constexpr uint32_t kReadBatch = 64;
constexpr uint32_t kReportBatch = 64;

// A HID keyboard reports which keys are down, not that one is repeating: a held key is the same
// report again, or, once Set_Idle has asked it to report only changes, no report at all. So this
// driver generates repeats, at these rates.
constexpr uint64_t kRepeatDelay = 500 * 1000;
constexpr uint64_t kRepeatInterval = 33 * 1000;

// The usages a keyboard sends, which stay inside the driver; callers see the transport-independent
// Key enum from keyboard.capnp.
constexpr uint32_t kUsageFirstKey = 0x04;
constexpr uint32_t kUsageCapsLock = 0x39;
constexpr uint32_t kUsageScrollLock = 0x47;
constexpr uint32_t kUsageNumLock = 0x53;
constexpr uint32_t kUsageFirstModifier = 0xe0;

// The consumer page's, as hid::KeysDown numbers them.
constexpr uint32_t kUsageBrightnessUp = hid::kConsumerKeys + 0x6f;
constexpr uint32_t kUsageBrightnessDown = hid::kConsumerKeys + 0x70;
constexpr uint32_t kUsageNextTrack = hid::kConsumerKeys + 0xb5;
constexpr uint32_t kUsagePreviousTrack = hid::kConsumerKeys + 0xb6;
constexpr uint32_t kUsageStop = hid::kConsumerKeys + 0xb7;
constexpr uint32_t kUsagePlayPause = hid::kConsumerKeys + 0xcd;
constexpr uint32_t kUsageMute = hid::kConsumerKeys + 0xe2;
constexpr uint32_t kUsageVolumeUp = hid::kConsumerKeys + 0xe9;
constexpr uint32_t kUsageVolumeDown = hid::kConsumerKeys + 0xea;

// What a Mac keyboard's Launchpad key sends, which the usage tables name a soft key, and the usage
// they have for showing every application.
constexpr uint32_t kUsageLaunchpad = hid::kConsumerKeys + 0x2a0;
constexpr uint32_t kUsageAllApplications = hid::kConsumerKeys + 0x2a2;

// Whether a HID device's report descriptor has a pointer beside its keyboard that something other
// than its keys may move: a digitizer application, or a mouse or pointer application unless its
// interface, which declares `boot`, is where keys move one (see hid::keysMovePointer).
bool reportsLoosePointer(const hid::ReportMap &reports, ::HidBoot boot) {
  constexpr uint16_t kGenericDesktop = 0x01;
  constexpr uint16_t kPointer = 0x01;
  constexpr uint16_t kMouse = 0x02;
  constexpr uint16_t kDigitizers = 0x0d;
  for (const auto &application : reports.applications()) {
    if (((application.usagePage == kGenericDesktop) &&
         ((application.usage == kPointer) || (application.usage == kMouse)) &&
         !hid::keysMovePointer(boot)) ||
        (application.usagePage == kDigitizers)) {
      return true;
    }
  }
  return false;
}

::Key translateUsage(uint32_t usage) {
  switch (usage) {
  case 0x04:
    return ::Key::A;
  case 0x05:
    return ::Key::B;
  case 0x06:
    return ::Key::C;
  case 0x07:
    return ::Key::D;
  case 0x08:
    return ::Key::E;
  case 0x09:
    return ::Key::F;
  case 0x0a:
    return ::Key::G;
  case 0x0b:
    return ::Key::H;
  case 0x0c:
    return ::Key::I;
  case 0x0d:
    return ::Key::J;
  case 0x0e:
    return ::Key::K;
  case 0x0f:
    return ::Key::L;
  case 0x10:
    return ::Key::M;
  case 0x11:
    return ::Key::N;
  case 0x12:
    return ::Key::O;
  case 0x13:
    return ::Key::P;
  case 0x14:
    return ::Key::Q;
  case 0x15:
    return ::Key::R;
  case 0x16:
    return ::Key::S;
  case 0x17:
    return ::Key::T;
  case 0x18:
    return ::Key::U;
  case 0x19:
    return ::Key::V;
  case 0x1a:
    return ::Key::W;
  case 0x1b:
    return ::Key::X;
  case 0x1c:
    return ::Key::Y;
  case 0x1d:
    return ::Key::Z;
  case 0x1e:
    return ::Key::DIGIT1;
  case 0x1f:
    return ::Key::DIGIT2;
  case 0x20:
    return ::Key::DIGIT3;
  case 0x21:
    return ::Key::DIGIT4;
  case 0x22:
    return ::Key::DIGIT5;
  case 0x23:
    return ::Key::DIGIT6;
  case 0x24:
    return ::Key::DIGIT7;
  case 0x25:
    return ::Key::DIGIT8;
  case 0x26:
    return ::Key::DIGIT9;
  case 0x27:
    return ::Key::DIGIT0;
  case 0x28:
    return ::Key::ENTER;
  case 0x29:
    return ::Key::ESCAPE;
  case 0x2a:
    return ::Key::BACKSPACE;
  case 0x2b:
    return ::Key::TAB;
  case 0x2c:
    return ::Key::SPACE;
  case 0x2d:
    return ::Key::MINUS;
  case 0x2e:
    return ::Key::EQUAL;
  case 0x2f:
    return ::Key::LEFT_BRACKET;
  case 0x30:
    return ::Key::RIGHT_BRACKET;
  // The key beside Enter on keyboards that have one there, the same key as the backslash above on
  // keyboards that do not.
  case 0x31:
  case 0x32:
    return ::Key::BACKSLASH;
  case 0x33:
    return ::Key::SEMICOLON;
  case 0x34:
    return ::Key::APOSTROPHE;
  case 0x35:
    return ::Key::GRAVE;
  case 0x36:
    return ::Key::COMMA;
  case 0x37:
    return ::Key::PERIOD;
  case 0x38:
    return ::Key::SLASH;
  case kUsageCapsLock:
    return ::Key::CAPS_LOCK;
  case 0x49:
    return ::Key::INSERT;
  case 0x4a:
    return ::Key::HOME;
  case 0x4b:
    return ::Key::PAGE_UP;
  case 0x4c:
    return ::Key::DELETE;
  case 0x4d:
    return ::Key::END;
  case 0x4e:
    return ::Key::PAGE_DOWN;
  case 0x4f:
    return ::Key::RIGHT;
  case 0x50:
    return ::Key::LEFT;
  case 0x51:
    return ::Key::DOWN;
  case 0x52:
    return ::Key::UP;
  case 0x46:
    return ::Key::PRINT_SCREEN;
  case kUsageScrollLock:
    return ::Key::SCROLL_LOCK;
  case 0x48:
    return ::Key::PAUSE;
  case kUsageNumLock:
    return ::Key::NUM_LOCK;
  case 0x54:
    return ::Key::KP_DIVIDE;
  case 0x55:
    return ::Key::KP_MULTIPLY;
  case 0x56:
    return ::Key::KP_SUBTRACT;
  case 0x57:
    return ::Key::KP_ADD;
  case 0x58:
    return ::Key::KP_ENTER;
  // Keypad 1 to 9, then 0, as on the keypad's rows.
  case 0x62:
    return ::Key::KP0;
  case 0x63:
    return ::Key::KP_DECIMAL;
  case 0x65:
    return ::Key::MENU;
  case 0x67:
    return ::Key::KP_EQUAL;
  case 0x7f:
  case kUsageMute:
    return ::Key::VOLUME_MUTE;
  case 0x80:
  case kUsageVolumeUp:
    return ::Key::VOLUME_UP;
  case 0x81:
  case kUsageVolumeDown:
    return ::Key::VOLUME_DOWN;
  case kUsageBrightnessUp:
    return ::Key::BRIGHTNESS_UP;
  case kUsageBrightnessDown:
    return ::Key::BRIGHTNESS_DOWN;
  case kUsagePlayPause:
    return ::Key::MEDIA_PLAY_PAUSE;
  case kUsageNextTrack:
    return ::Key::MEDIA_NEXT;
  case kUsagePreviousTrack:
    return ::Key::MEDIA_PREVIOUS;
  case kUsageStop:
    return ::Key::MEDIA_STOP;
  case kUsageLaunchpad:
  case kUsageAllApplications:
    return ::Key::LAUNCHER;
  case 0xe0:
    return ::Key::LEFT_CONTROL;
  case 0xe1:
    return ::Key::LEFT_SHIFT;
  case 0xe2:
    return ::Key::LEFT_ALT;
  case 0xe3:
    return ::Key::LEFT_SUPER;
  case 0xe4:
    return ::Key::RIGHT_CONTROL;
  case 0xe5:
    return ::Key::RIGHT_SHIFT;
  case 0xe6:
    return ::Key::RIGHT_ALT;
  case 0xe7:
    return ::Key::RIGHT_SUPER;
  default:
    // F1 to F12, keypad 1 to 9 and F13 to F24 are each consecutive in both.
    if (usage >= 0x3a && usage <= 0x45) {
      return static_cast<::Key>(static_cast<uint16_t>(::Key::F1) + (usage - 0x3a));
    }
    if (usage >= 0x59 && usage <= 0x61) {
      return static_cast<::Key>(static_cast<uint16_t>(::Key::KP1) + (usage - 0x59));
    }
    if (usage >= 0x68 && usage <= 0x73) {
      return static_cast<::Key>(static_cast<uint16_t>(::Key::F13) + (usage - 0x68));
    }
    return ::Key::UNKNOWN;
  }
}

// Whether a held key should repeat. Modifiers and locks do not: they mean "held", and repeating
// adds nothing. Of the consumer controls, those that step a level do.
bool repeatable(uint32_t usage) {
  if (usage >= hid::kConsumerKeys) {
    return (usage == kUsageVolumeUp) || (usage == kUsageVolumeDown) ||
           (usage == kUsageBrightnessUp) || (usage == kUsageBrightnessDown);
  }
  return (usage >= kUsageFirstKey) && (usage < kUsageFirstModifier) && (usage != kUsageCapsLock) &&
         (usage != kUsageNumLock) && (usage != kUsageScrollLock);
}

// Microseconds on the monotonic clock, for the events this driver makes itself.
uint64_t now() {
  uint64_t nanoseconds = 0;
  (void)base::clockGet(Clock::kMonotonic, &nanoseconds);
  return nanoseconds / 1000;
}

struct BufferedEvent {
  ::Key key = ::Key::UNKNOWN;
  ::KeyAction action = ::KeyAction::RELEASE;

  // When the report that brought it arrived, or for a repeat, when it was made; see keyboard.capnp.
  uint64_t time = 0;
};
} // namespace

struct BoundDevice {
  BoundDevice(base::Executor &executor, std::string name, base::Channel channel)
      : name(std::move(name)),
        transport(executor, std::move(channel), rpc::HidDevice::kInterfaceId), hid(transport),
        ready(executor) {
    transport.start();
  }

  std::string name;
  base::rpc::Client transport;
  rpc::HidDevice::Client hid;
  bool online = true;

  hid::ReportMap reports;
  ::HidBoot boot = ::HidBoot::UNKNOWN;
  hid::KeyboardLayout layout;
  std::deque<BufferedEvent> events;

  // Reads waiting for an event, woken when one is queued and when the device goes.
  base::Waiters ready;

  // The keys down after the last report. A report says which of the keys it covers are down each
  // time, so presses and releases are the difference it makes.
  hid::KeysDown down;

  // Whether the keyboard leaves what its fn key changes to this driver, and what each key that is
  // down meant when it was pressed, which its release has to match.
  bool apple = false;
  std::map<uint32_t, uint32_t> meanings;

  // The repeating usage, and the current repeat generation: a task started for an earlier key sees
  // the generation has moved on and stops rather than repeating over its replacement.
  uint32_t repeating = 0;
  uint64_t generation = 0;

  // The Caps Lock light as the compositor last asked, sent again after a resume, since the keyboard
  // comes back from losing power with its lights out.
  bool capsLock = false;

  std::unique_ptr<rpc::DeviceProvider::Server> providerServer;
  std::vector<std::unique_ptr<rpc::Keyboard::Server>> callers;
};

namespace {
void push(BoundDevice &device, ::Key key, ::KeyAction action, uint64_t time) {
  if (key == ::Key::UNKNOWN) {
    return;
  }
  if (device.events.size() == kBufferedEvents) {
    device.events.pop_front();
  }
  device.events.push_back({key, action, time});
}

base::Task repeat(base::Executor &executor, BoundDevice &device, ::Key key, uint64_t generation) {
  auto timer = base::Timer::create();
  auto wait = kRepeatDelay;
  for (;;) {
    timer.setAfter(std::chrono::microseconds(wait));
    auto status = co_await base::Awaitable(executor, timer.handle());
    if ((status != SystemCallError::kSuccess) || (device.generation != generation) ||
        !device.online) {
      co_return;
    }

    push(device, key, ::KeyAction::REPEAT, now());
    device.ready.notify();
    wait = kRepeatInterval;
  }
}

// What a key that has just gone down means, until it is released.
uint32_t press(BoundDevice &device, uint32_t usage, bool fn) {
  auto meaning = device.apple ? hid::appleKey(usage, fn) : usage;
  if (meaning != usage) {
    device.meanings[usage] = meaning;
  }
  return meaning;
}

uint32_t release(BoundDevice &device, uint32_t usage) {
  auto found = device.meanings.find(usage);
  if (found == device.meanings.end()) {
    return usage;
  }
  auto meaning = found->second;
  device.meanings.erase(found);
  return meaning;
}

// Computes what changed since the last report.
void accept(base::Executor &executor, BoundDevice &device, const hid::KeysDown &down,
            uint64_t time) {
  bool changed = false;
  uint32_t pressed = 0;
  auto repeated = ::Key::UNKNOWN;
  for (uint32_t usage = 0; usage < down.size(); ++usage) {
    if (down[usage] == device.down[usage]) {
      continue;
    }

    auto meaning = down[usage] ? press(device, usage, down[hid::kFnKey]) : release(device, usage);
    auto key = translateUsage(meaning);
    push(device, key, down[usage] ? ::KeyAction::PRESS : ::KeyAction::RELEASE, time);
    changed = changed || (key != ::Key::UNKNOWN);
    if (down[usage] && repeatable(meaning) && (key != ::Key::UNKNOWN)) {
      pressed = usage;
      repeated = key;
    }
  }

  // The last key pressed repeats, until it is released. A modifier pressed while a letter is held
  // leaves the letter repeating, as keyboards do; the generation change stops the previous key's
  // task.
  if (pressed) {
    device.repeating = pressed;
    ++device.generation;
    executor.spawn(repeat(executor, device, repeated, device.generation));
  } else if (device.repeating && !down[device.repeating]) {
    device.repeating = 0;
    ++device.generation;
  }

  device.down = down;
  if (changed) {
    device.ready.notify();
  }
}

// Releases every key held down and stops repeating, for a reader that will hear nothing more about
// them: a reader that saw a press must see its release, or the key stays down indefinitely.
void releaseHeld(BoundDevice &device) {
  device.repeating = 0;
  ++device.generation;
  for (uint32_t usage = 0; usage < device.down.size(); ++usage) {
    if (device.down[usage]) {
      push(device, translateUsage(release(device, usage)), ::KeyAction::RELEASE, now());
    }
  }
  device.down.reset();
  device.ready.notify();
}

// Sends the lights the device last asked for, if it has a Caps Lock light. False if the transport
// refused the report.
base::Async<bool> light(BoundDevice &device) {
  auto report = device.layout.lights(device.capsLock);
  if (!report || !device.online) {
    co_return true;
  }
  auto request = device.hid.setOutputRequest();
  request.setReportId(report->reportId);
  request.setReport(capnp::Data::Reader(report->body.data(), report->body.size()));
  auto sent = co_await request.send();
  if (!sent.ok()) {
    base::logWarning("%s would not take its lights: %ld.", device.name.c_str(),
                     static_cast<long>(sent.status()));
  }
  co_return sent.ok();
}

// Reads reports from the transport until it goes away.
base::Task pump(base::Executor &executor, BoundDevice &device) {
  auto identified = device.reports.identified();
  while (device.online) {
    auto request = device.hid.readRequest();
    request.setCount(kReportBatch);
    auto received = co_await request.send();
    if (!received.ok()) {
      if (received.status() != SystemCallError::kCanceled) {
        base::logWarning("Reading %s stopped with %ld.", device.name.c_str(),
                         static_cast<long>(received.status()));
      }
      break;
    }

    for (auto report : received.results().getReports()) {
      auto data = report.getData();
      const auto *body = data.begin();
      auto length = data.size();
      uint8_t id = 0;
      if (identified) {
        if (!length) {
          continue;
        }
        id = body[0];
        ++body;
        --length;
      }

      auto down = device.down;
      if (device.layout.decode(id, body, length, down)) {
        accept(executor, device, down, report.getTime());
      }
    }
  }

  device.online = false;
  releaseHeld(device);
}
} // namespace

class KeyboardService : public rpc::Keyboard::Service {
public:
  explicit KeyboardService(BoundDevice &device) : device_(device) {}

  base::rpc::Handled read(ReadContext context) override {
    auto wanted = std::min(context.params().getCount(), kReadBatch);
    if (!wanted) {
      context.results().initEvents(0);
      context.reply();
      co_return;
    }

    while (device_.events.empty()) {
      if (!device_.online) {
        context.fail(SystemCallError::kCanceled);
        co_return;
      }
      co_await device_.ready;
    }

    auto count = std::min<size_t>(wanted, device_.events.size());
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
    if (!(co_await light(device_))) {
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
    if (!device_.online) {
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

  // A key held as the machine sleeps is released, since the keyboard's power-on state after
  // waking is every key up, and it reports nothing until one changes.
  //
  // A keypress should wake the machine, but a device that also reports a pointer would wake for
  // that too, whatever moved it: such a keyboard answers as a pointer does, unless its keys move
  // the pointer. Consumer controls alone, as a headset has, have no say; a keyboard's wake the
  // machine if its keys do.
  base::rpc::Handled suspend(SuspendContext context) override {
    releaseHeld(device_);
    context.results().setWake(reportsLoosePointer(device_.reports, device_.boot) ? ::Wake::NEVER
                              : device_.layout.typing() ? ::Wake::WAKE
                                                        : ::Wake::INDIFFERENT);
    context.reply();
    co_return;
  }

  // The transport brought the device back before this, as the manager resumes a bus first, and
  // the keyboard woke with its lights out.
  base::rpc::Handled resume(ResumeContext context) override {
    if (device_.capsLock) {
      (void)co_await light(device_);
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled detach(DetachContext context) override {
    device_.online = false;
    device_.transport.stop();
    device_.ready.notify();
    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  BoundDevice &device_;
  KeyboardService service_;
};

class HidKeyboard : public rpc::DriverProvider::Service {
public:
  explicit HidKeyboard(base::Executor &executor) : executor_(executor) {}

  base::rpc::Handled bind(BindContext context) override {
    std::string name = context.params().getDevice().getName().cStr();
    auto channel = context.paramHandles.transport.take();
    if (!channel.valid()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto device = std::make_unique<BoundDevice>(executor_, name, std::move(channel));
    auto described = co_await device->hid.describeRequest().send();
    if (!described.ok()) {
      device->transport.stop();
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto descriptor = described.results().getReportDescriptor();
    std::vector<uint16_t> collections;
    for (auto collection : described.results().getCollections()) {
      collections.push_back(collection);
    }
    if (!device->reports.parse(descriptor.begin(), descriptor.size()) ||
        !device->layout.describe(device->reports, collections)) {
      device->transport.stop();
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    // Other makers' keyboards may report an fn key too, but send what it changes themselves.
    constexpr uint16_t kAppleUsb = 0x05ac;
    constexpr uint16_t kAppleBluetooth = 0x004c;
    auto vendor = described.results().getVendor();
    device->apple =
        device->layout.hasFn() && ((vendor == kAppleUsb) || (vendor == kAppleBluetooth));
    device->boot = described.results().getBoot();
    executor_.spawn(pump(executor_, *device));
    servers_.push_back(std::make_unique<KeyboardDeviceServer>(executor_, *device));
    auto pair = base::Channel::create();
    device->providerServer = std::make_unique<rpc::DeviceProvider::Server>(
        executor_, std::move(pair.first), *servers_.back());
    device->providerServer->start();

    base::logInfo("Took %s: HID %s %04x:%04x, %u key(s) per report.", name.c_str(),
                  device->layout.typing() ? "keyboard" : "consumer controls",
                  described.results().getVendor(), described.results().getProduct(),
                  device->layout.keys());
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

class Provider : public rpc::Provider::Service {
public:
  Provider(base::Executor &executor, HidKeyboard &driver) : executor_(executor), driver_(driver) {}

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
  HidKeyboard &driver_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace desktop::hid_keyboard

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

  desktop::hid_keyboard::HidKeyboard driver(executor);
  desktop::hid_keyboard::Provider answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
  server.start();
  executor.run();
  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}

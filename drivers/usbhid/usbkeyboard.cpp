/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   USB HID keyboard driver
 *   Desktop Drivers
 **********************************************************/
#include "../hid/report.h"
#include "interface.h"

#include <array>
#include <base/channel.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/rpc/server.h>
#include <base/timer.h>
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

namespace desktop::usb_hid {
namespace {
constexpr size_t kBufferedEvents = 1024;
constexpr uint32_t kReadBatch = 64;

// The most keys one keyboard report may report pressed or released at once. The boot report holds
// six, and a descriptor claiming far more describes something other than a keyboard.
constexpr unsigned kMaximumSlots = 64;

// A HID keyboard reports which keys are down, not that one is repeating: a held key is the same
// report again, or, once Set_Idle has asked it to report only changes, no report at all. So this
// driver generates repeats, at these rates.
constexpr uint64_t kRepeatDelay = 500 * 1000;
constexpr uint64_t kRepeatInterval = 33 * 1000;

// The usages a keyboard sends, which stay inside the driver; callers see the transport-independent
// Key enum from keyboard.capnp. Usages below four signal a non-report (most commonly, too many keys
// down to list) and are never keys.
constexpr uint32_t kUsageFirstKey = 0x04;
constexpr uint32_t kUsageCapsLock = 0x39;
constexpr uint32_t kUsageScrollLock = 0x47;
constexpr uint32_t kUsageNumLock = 0x53;
constexpr uint32_t kUsageFirstModifier = 0xe0;
constexpr uint32_t kUsageCount = 256;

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
    return ::Key::VOLUME_MUTE;
  case 0x80:
    return ::Key::VOLUME_UP;
  case 0x81:
    return ::Key::VOLUME_DOWN;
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
// adds nothing.
bool repeatable(uint32_t usage) {
  return (usage >= kUsageFirstKey) && (usage < kUsageFirstModifier) && (usage != kUsageCapsLock) &&
         (usage != kUsageNumLock) && (usage != kUsageScrollLock);
}

struct BufferedEvent {
  ::Key key = ::Key::UNKNOWN;
  ::KeyAction action = ::KeyAction::RELEASE;
};

struct BoundDevice {
  explicit BoundDevice(base::Executor &executor) : interface(executor) {}

  Interface interface;
  std::deque<BufferedEvent> events;
  base::Channel readyRead;
  base::Channel readyWrite;

  // The usages the last report listed as down. HID keyboards report their whole state each time, so
  // presses and releases are the difference between consecutive reports.
  std::array<bool, kUsageCount> down = {};

  // The repeating usage, and the current repeat generation: a task started for an earlier key sees
  // the generation has moved on and stops rather than repeating over its replacement.
  uint32_t repeating = 0;
  uint64_t generation = 0;

  std::unique_ptr<rpc::DeviceProvider::Server> providerServer;
  std::vector<std::unique_ptr<rpc::Keyboard::Server>> callers;
};

void signalEvents(BoundDevice &device) {
  auto status = base::channelWrite(device.readyWrite.handle(), nullptr, 0, nullptr, 0);
  if ((status != SystemCallError::kSuccess) && (status != SystemCallError::kNotReady)) {
    base::logWarning("%s failed to signal keyboard input: %ld.", device.interface.name().c_str(),
                     static_cast<long>(status));
  }
}

void push(BoundDevice &device, ::Key key, ::KeyAction action) {
  if (key == ::Key::UNKNOWN) {
    return;
  }
  if (device.events.size() == kBufferedEvents) {
    device.events.pop_front();
  }
  device.events.push_back({key, action});
}

base::Task repeat(base::Executor &executor, BoundDevice &device, ::Key key, uint64_t generation) {
  auto timer = base::Timer::create();
  auto wait = kRepeatDelay;
  for (;;) {
    timer.setAfter(std::chrono::microseconds(wait));
    auto status = co_await base::Awaitable(executor, timer.handle());
    if ((status != SystemCallError::kSuccess) || (device.generation != generation) ||
        !device.interface.online()) {
      co_return;
    }

    push(device, key, ::KeyAction::REPEAT);
    signalEvents(device);
    wait = kRepeatInterval;
  }
}

// Computes what changed since the last report.
void accept(base::Executor &executor, BoundDevice &device, const uint8_t *report, size_t length) {
  // A report shorter than the descriptor says leaves fields unread, which taken literally would
  // release every key in them at once, so the report is ignored.
  if (length < device.interface.reports().length(device.interface.identifier())) {
    return;
  }

  std::array<bool, kUsageCount> down = {};
  for (const auto &field : device.interface.reports().fields()) {
    if ((field.usagePage != kPageKeyboard) || (field.reportId != device.interface.identifier())) {
      continue;
    }

    if (field.variable) {
      // One key per bit, as modifiers are reported.
      if ((field.usage < kUsageCount) && fieldValue(field, report, length)) {
        down[field.usage] = true;
      }
      continue;
    }

    // An array: each slot names a key that is down.
    for (unsigned slot = 0; (slot < field.count) && (slot < kMaximumSlots); ++slot) {
      auto usage = static_cast<uint32_t>(fieldValue(field, report, length, slot));
      if ((usage >= kUsageFirstKey) && (usage < kUsageCount) && (usage >= field.usageMinimum) &&
          (usage <= field.usageMaximum)) {
        down[usage] = true;
      }
    }
  }

  bool changed = false;
  uint32_t pressed = 0;
  for (uint32_t usage = 0; usage < kUsageCount; ++usage) {
    if (down[usage] == device.down[usage]) {
      continue;
    }

    auto key = translateUsage(usage);
    push(device, key, down[usage] ? ::KeyAction::PRESS : ::KeyAction::RELEASE);
    changed = changed || (key != ::Key::UNKNOWN);
    if (down[usage] && repeatable(usage) && (key != ::Key::UNKNOWN)) {
      pressed = usage;
    }
  }

  // The last key pressed repeats, until it is released. A modifier pressed while a letter is held
  // leaves the letter repeating, as keyboards do; the generation change stops the previous key's
  // task.
  if (pressed) {
    device.repeating = pressed;
    ++device.generation;
    executor.spawn(repeat(executor, device, translateUsage(pressed), device.generation));
  } else if (device.repeating && !down[device.repeating]) {
    device.repeating = 0;
    ++device.generation;
  }

  device.down = down;
  if (changed) {
    signalEvents(device);
  }
}

// Releases every key held down and stops repeating, for a reader that will hear nothing more about
// them: a reader that saw a press must see its release, or the key stays down indefinitely.
void releaseHeld(BoundDevice &device) {
  device.repeating = 0;
  ++device.generation;
  for (uint32_t usage = 0; usage < kUsageCount; ++usage) {
    if (device.down[usage]) {
      push(device, translateUsage(usage), ::KeyAction::RELEASE);
    }
  }
  device.down = {};
  signalEvents(device);
}

base::Task pump(base::Executor &executor, BoundDevice &device) {
  while (device.interface.online()) {
    auto length = co_await device.interface.read();
    if (!device.interface.online()) {
      break;
    }
    if (!length) {
      continue;
    }
    accept(executor, device, device.interface.report(), length);
  }

  releaseHeld(device);
}
} // namespace

class KeyboardService : public rpc::Keyboard::Service {
public:
  KeyboardService(base::Executor &executor, BoundDevice &device)
      : executor_(executor), device_(device) {}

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

    // Consume the transition signal when the data was already present before this call began.
    size_t bytes = 0;
    size_t handles = 0;
    (void)base::channelRead(device_.readyRead.handle(), nullptr, &bytes, nullptr, &handles);

    auto count = wanted < device_.events.size() ? wanted : device_.events.size();
    auto events = context.results().initEvents(static_cast<unsigned>(count));
    for (size_t i = 0; i < count; ++i) {
      events[i].setKey(device_.events.front().key);
      events[i].setAction(device_.events.front().action);
      device_.events.pop_front();
    }

    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  BoundDevice &device_;
};

class KeyboardDeviceServer : public rpc::DeviceProvider::Service {
public:
  KeyboardDeviceServer(base::Executor &executor, BoundDevice &device)
      : executor_(executor), device_(device), service_(executor, device) {}

  base::rpc::Handled connect(ConnectContext context) override {
    if (!device_.interface.online()) {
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
  base::rpc::Handled suspend(SuspendContext context) override {
    releaseHeld(device_);
    context.reply();
    co_return;
  }

  base::rpc::Handled resume(ResumeContext context) override {
    (void)co_await device_.interface.resume();
    context.reply();
    co_return;
  }

  base::rpc::Handled detach(DetachContext context) override {
    device_.interface.detach();
    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  BoundDevice &device_;
  KeyboardService service_;
};

class UsbKeyboard : public rpc::DriverProvider::Service {
public:
  explicit UsbKeyboard(base::Executor &executor) : executor_(executor) {}

  base::rpc::Handled bind(BindContext context) override {
    auto device = std::make_unique<BoundDevice>(executor_);
    std::string name = context.params().getDevice().getName().cStr();
    if (!(co_await device->interface.open(name, context.paramHandles.transport.take()))) {
      device->interface.detach();
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    // A keyboard is identified by reporting which keys are down. A pointer's interface has the same
    // class on the same bus and declines this driver's device list for the mirror-image reason.
    unsigned keys = 0;
    for (const auto &field : device->interface.reports().fields()) {
      if (field.usagePage == kPageKeyboard) {
        keys += field.variable ? 1 : field.count;
      }
    }
    if (!keys) {
      device->interface.detach();
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto signal = base::Channel::create();
    device->readyRead = std::move(signal.first);
    device->readyWrite = std::move(signal.second);

    executor_.spawn(pump(executor_, *device));
    auto pair = base::Channel::create();
    servers_.push_back(std::make_unique<KeyboardDeviceServer>(executor_, *device));
    device->providerServer = std::make_unique<rpc::DeviceProvider::Server>(
        executor_, std::move(pair.first), *servers_.back());
    device->providerServer->start();

    base::logInfo("Took %s: USB keyboard %04x:%04x, %u key(s) per report.", name.c_str(),
                  device->interface.vendor(), device->interface.product(), keys);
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
  KeyboardProvider(base::Executor &executor, UsbKeyboard &driver)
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
  UsbKeyboard &driver_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace desktop::usb_hid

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

  desktop::usb_hid::UsbKeyboard driver(executor);
  desktop::usb_hid::KeyboardProvider answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
  server.start();
  executor.run();
  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}

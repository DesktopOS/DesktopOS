/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   USB HID keyboard driver
 *   Desktop Drivers
 **********************************************************/
#include "interface.h"
#include "report.h"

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

// What one keyboard report may say went down or came up at once. Six is what the boot report holds,
// and a descriptor claiming far more is describing something other than a keyboard.
constexpr unsigned kMaximumSlots = 64;

// A HID keyboard says which keys are down, not that one of them is repeating: a key held is the
// same report arriving again, or -- once Set_Idle has asked the device to speak only on change --
// no report at all. So repeating is this driver's to do, and these are what it does it at.
constexpr uint64_t kRepeatDelay = 500 * 1000;
constexpr uint64_t kRepeatInterval = 33 * 1000;

// The usages a keyboard sends, which stop at the driver: callers see the transport-independent Key
// enum from keyboard.capnp. Usages below four are how a keyboard says its report is not a report --
// that too many keys are down to name them, most of all -- and never a key.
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
  // The key beside Enter on a keyboard that has one there, which is the same key as the backslash
  // above on a keyboard that does not.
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
  case 0x58:
    return ::Key::ENTER;
  case 0xe0:
    return ::Key::LEFT_CONTROL;
  case 0xe1:
    return ::Key::LEFT_SHIFT;
  case 0xe2:
    return ::Key::LEFT_ALT;
  case 0xe4:
    return ::Key::RIGHT_CONTROL;
  case 0xe5:
    return ::Key::RIGHT_SHIFT;
  case 0xe6:
    return ::Key::RIGHT_ALT;
  default:
    return ::Key::UNKNOWN;
  }
}

// Whether holding this key down should go on producing it. A modifier and a lock do not: what they
// mean is that they are held, and saying so again says nothing new.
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

  // Which usages the last report said were down. A HID keyboard reports its whole state every time,
  // so what went down and what came up is the difference between two of them.
  std::array<bool, kUsageCount> down = {};

  // Which usage is repeating, and which repeat is the live one: a task started for an earlier key
  // finds a generation that has moved on and ends rather than typing over the key that replaced it.
  uint32_t repeating = 0;
  uint64_t generation = 0;

  base::Channel provider;
  std::unique_ptr<rpc::DeviceProvider::Server> providerServer;
  std::vector<std::unique_ptr<rpc::Keyboard::Server>> callers;
};

void signalEvents(BoundDevice &device) {
  auto status = base::channelWrite(device.readyWrite.handle(), nullptr, 0, nullptr, 0);
  if ((status != SystemCallError::kSuccess) && (status != SystemCallError::kNotReady)) {
    base::logWarning("%s could not signal keyboard input: %ld.", device.interface.name().c_str(),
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
    timer.set(kSystemCallTimerRelative, wait);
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

// Turns one report into what changed since the last one.
void accept(base::Executor &executor, BoundDevice &device, const uint8_t *report, size_t length) {
  // A report shorter than the descriptor says leaves fields nothing read: taken at face value that
  // is every key in them coming up at once, which is worse than ignoring the report.
  if (length < device.interface.reports().length(device.interface.identifier())) {
    return;
  }

  std::array<bool, kUsageCount> down = {};
  for (const auto &field : device.interface.reports().fields()) {
    if ((field.usagePage != kPageKeyboard) || (field.reportId != device.interface.identifier())) {
      continue;
    }

    if (field.variable) {
      // One key per bit, which is how the modifiers are reported.
      if ((field.usage < kUsageCount) && fieldValue(field, report, length)) {
        down[field.usage] = true;
      }
      continue;
    }

    // An array: every slot names something that is down.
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

  // What repeats is the key that went down last, and nothing at all once that key comes up. A
  // modifier pressed while a letter is held leaves the letter repeating, which is what a keyboard
  // does; the generation moving on is what ends the task the previous key started.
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

  // Nothing more will arrive, so anything held is held no longer: a reader that saw the press must
  // see the release, or the key is down for as long as it runs.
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
    auto server =
        std::make_unique<rpc::Keyboard::Server>(executor_, context.paramHandles.client, service_);
    server->start();
    device_.callers.push_back(std::move(server));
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
    if (!(co_await device->interface.open(name, context.paramHandles.transport))) {
      device->interface.detach();
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    // What makes this a keyboard is that it says which keys are down. A pointer's interface is the
    // same class on the same bus and declines this driver's list for the mirror of this reason.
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
    device->provider = std::move(pair.first);
    servers_.push_back(std::make_unique<KeyboardDeviceServer>(executor_, *device));
    device->providerServer = std::make_unique<rpc::DeviceProvider::Server>(
        executor_, device->provider.handle(), *servers_.back());
    device->providerServer->start();

    base::logInfo("Took %s: USB keyboard %04x:%04x, %u key(s) per report.", name.c_str(),
                  device->interface.vendor(), device->interface.product(), keys);
    context.handles.provider = pair.second.release();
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
        executor_, context.paramHandles.client, driver_);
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
    desktop::base::logWarning("Not started as a service, so there is nothing to answer.");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("No port to run on.");
    return 1;
  }

  desktop::usb_hid::UsbKeyboard driver(executor);
  desktop::usb_hid::KeyboardProvider answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, provider, answering);
  server.start();
  executor.run();
  desktop::base::logError("The loop ended, which it should not have.");
  return 1;
}

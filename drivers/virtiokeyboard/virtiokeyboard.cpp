/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Virtio keyboard driver
 *   Desktop Drivers
 **********************************************************/
#include <virtio/pci.h>
#include <virtio/queue.h>
#include <virtio/transport.h>

#include <base/channel.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/interrupt.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/vmar.h>
#include <deque>
#include <device.capnp.h>
#include <device.rpc.h>
#include <exception>
#include <keyboard.capnp.h>
#include <keyboard.rpc.h>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <vector>

namespace desktop {
namespace {
constexpr size_t kPageSize = 0x1000;
constexpr uint16_t kQueueSize = 64;
constexpr size_t kEventOffset = kPageSize;
constexpr size_t kBufferedEvents = 1024;
constexpr uint32_t kReadBatch = 64;

constexpr uint16_t kEventKey = 1;
constexpr uint8_t kConfigEventBits = 0x11;
constexpr size_t kConfigSelect = 0;
constexpr size_t kConfigSubselect = 1;
constexpr size_t kConfigSize = 2;
constexpr size_t kConfigData = 8;

// The evdev key codes the virtio input specification uses. They stay inside the driver; callers see
// the transport-independent Key enum from keyboard.capnp.
constexpr uint16_t kKeyEnter = 28;
constexpr uint16_t kKeyA = 30;
constexpr uint16_t kKeyCapsLock = 58;

struct VirtioEvent {
  uint16_t type;
  uint16_t code;
  uint32_t value;
} __attribute__((packed));

static_assert(sizeof(VirtioEvent) == 8);

struct BufferedEvent {
  ::Key key;
  ::KeyAction action;
};

::Key translateKey(uint16_t code) {
  switch (code) {
  case 1:
    return ::Key::ESCAPE;
  case 2:
    return ::Key::DIGIT1;
  case 3:
    return ::Key::DIGIT2;
  case 4:
    return ::Key::DIGIT3;
  case 5:
    return ::Key::DIGIT4;
  case 6:
    return ::Key::DIGIT5;
  case 7:
    return ::Key::DIGIT6;
  case 8:
    return ::Key::DIGIT7;
  case 9:
    return ::Key::DIGIT8;
  case 10:
    return ::Key::DIGIT9;
  case 11:
    return ::Key::DIGIT0;
  case 12:
    return ::Key::MINUS;
  case 13:
    return ::Key::EQUAL;
  case 14:
    return ::Key::BACKSPACE;
  case 15:
    return ::Key::TAB;
  case 16:
    return ::Key::Q;
  case 17:
    return ::Key::W;
  case 18:
    return ::Key::E;
  case 19:
    return ::Key::R;
  case 20:
    return ::Key::T;
  case 21:
    return ::Key::Y;
  case 22:
    return ::Key::U;
  case 23:
    return ::Key::I;
  case 24:
    return ::Key::O;
  case 25:
    return ::Key::P;
  case 26:
    return ::Key::LEFT_BRACKET;
  case 27:
    return ::Key::RIGHT_BRACKET;
  case kKeyEnter:
    return ::Key::ENTER;
  case 29:
    return ::Key::LEFT_CONTROL;
  case kKeyA:
    return ::Key::A;
  case 31:
    return ::Key::S;
  case 32:
    return ::Key::D;
  case 33:
    return ::Key::F;
  case 34:
    return ::Key::G;
  case 35:
    return ::Key::H;
  case 36:
    return ::Key::J;
  case 37:
    return ::Key::K;
  case 38:
    return ::Key::L;
  case 39:
    return ::Key::SEMICOLON;
  case 40:
    return ::Key::APOSTROPHE;
  case 41:
    return ::Key::GRAVE;
  case 42:
    return ::Key::LEFT_SHIFT;
  case 43:
    return ::Key::BACKSLASH;
  case 44:
    return ::Key::Z;
  case 45:
    return ::Key::X;
  case 46:
    return ::Key::C;
  case 47:
    return ::Key::V;
  case 48:
    return ::Key::B;
  case 49:
    return ::Key::N;
  case 50:
    return ::Key::M;
  case 51:
    return ::Key::COMMA;
  case 52:
    return ::Key::PERIOD;
  case 53:
    return ::Key::SLASH;
  case 54:
    return ::Key::RIGHT_SHIFT;
  case 56:
    return ::Key::LEFT_ALT;
  case 57:
    return ::Key::SPACE;
  case kKeyCapsLock:
    return ::Key::CAPS_LOCK;
  case 97:
    return ::Key::RIGHT_CONTROL;
  case 100:
    return ::Key::RIGHT_ALT;
  case 102:
    return ::Key::HOME;
  case 103:
    return ::Key::UP;
  case 104:
    return ::Key::PAGE_UP;
  case 105:
    return ::Key::LEFT;
  case 106:
    return ::Key::RIGHT;
  case 107:
    return ::Key::END;
  case 108:
    return ::Key::DOWN;
  case 109:
    return ::Key::PAGE_DOWN;
  case 110:
    return ::Key::INSERT;
  case 111:
    return ::Key::DELETE;
  case 113:
    return ::Key::VOLUME_MUTE;
  case 114:
    return ::Key::VOLUME_DOWN;
  case 115:
    return ::Key::VOLUME_UP;
  case 125:
    return ::Key::LEFT_SUPER;
  case 126:
    return ::Key::RIGHT_SUPER;
  case 224:
    return ::Key::BRIGHTNESS_DOWN;
  case 225:
    return ::Key::BRIGHTNESS_UP;
  case 55:
    return ::Key::KP_MULTIPLY;
  case 69:
    return ::Key::NUM_LOCK;
  case 70:
    return ::Key::SCROLL_LOCK;
  case 71:
    return ::Key::KP7;
  case 72:
    return ::Key::KP8;
  case 73:
    return ::Key::KP9;
  case 74:
    return ::Key::KP_SUBTRACT;
  case 75:
    return ::Key::KP4;
  case 76:
    return ::Key::KP5;
  case 77:
    return ::Key::KP6;
  case 78:
    return ::Key::KP_ADD;
  case 79:
    return ::Key::KP1;
  case 80:
    return ::Key::KP2;
  case 81:
    return ::Key::KP3;
  case 82:
    return ::Key::KP0;
  case 83:
    return ::Key::KP_DECIMAL;
  case 87:
    return ::Key::F11;
  case 88:
    return ::Key::F12;
  case 96:
    return ::Key::KP_ENTER;
  case 98:
    return ::Key::KP_DIVIDE;
  case 99:
    return ::Key::PRINT_SCREEN;
  case 117:
    return ::Key::KP_EQUAL;
  case 119:
    return ::Key::PAUSE;
  case 127:
    return ::Key::MENU;
  default:
    // F1 to F10 and F13 to F24 are consecutive in both enums.
    if (code >= 59 && code <= 68) {
      return static_cast<::Key>(static_cast<uint16_t>(::Key::F1) + (code - 59));
    }
    if (code >= 183 && code <= 194) {
      return static_cast<::Key>(static_cast<uint16_t>(::Key::F13) + (code - 183));
    }
    return ::Key::UNKNOWN;
  }
}

::KeyAction translateAction(uint32_t value) {
  switch (value) {
  case 0:
    return ::KeyAction::RELEASE;
  case 1:
    return ::KeyAction::PRESS;
  case 2:
    return ::KeyAction::REPEAT;
  default:
    return ::KeyAction::RELEASE;
  }
}

struct EventSlot {
  VirtioEvent *event = nullptr;
  uint64_t address = 0;
};

struct BoundDevice {
  std::string name;
  virtio::Transport *transport = nullptr;
  virtio::MmioTransport mmio;
  virtio::PciTransport pci;
  virtio::Queue queue;

  std::vector<base::Pageset> regions;
  std::vector<base::Vmar> regionMappings;
  volatile uint8_t *bars[6] = {};
  bool onPci = false;
  uint64_t messageAddress = 0;
  uint32_t messageData = 0;

  base::Pageset registers;
  base::Vmar registerMapping;
  base::Interrupt interrupt;
  base::Pageset dma;
  base::Vmar dmaMapping;
  uint8_t *pool = nullptr;
  uint64_t poolAddress = 0;

  size_t poolExtent = 0;

  // Between suspend and resume, when the device is reset and its queue forgotten.
  bool suspended = false;

  std::vector<EventSlot> slots;
  std::vector<size_t> descriptorSlots;
  std::deque<BufferedEvent> events;
  base::Channel readyRead;
  base::Channel readyWrite;

  std::unique_ptr<rpc::DeviceProvider::Server> providerServer;
  std::vector<std::unique_ptr<rpc::Keyboard::Server>> callers;
};

uint8_t *mapRegisters(BoundDevice &device, ::Device::Reader description) {
  auto extent =
      static_cast<size_t>(description.getRegisterOffset() + description.getRegisterSize());
  auto rounded = (extent + kPageSize - 1) & ~(kPageSize - 1);
  device.registerMapping = base::Vmar::reserve(kCurrentAddressSpace, rounded);
  auto mapped = device.registerMapping.map(device.registers, rounded, MemoryPermissions::kReadWrite,
                                           MemoryCache::kStrongUncacheable, 0,
                                           device.registerMapping.start());
  return reinterpret_cast<uint8_t *>(mapped) + description.getRegisterOffset();
}

bool supportsKeyboard(virtio::Transport &transport) {
  transport.writeConfiguration8(kConfigSelect, kConfigEventBits);
  transport.writeConfiguration8(kConfigSubselect, kEventKey);
  auto size = transport.readConfiguration8(kConfigSize);

  // A keyboard must at least produce letters, Enter and Caps Lock. This keeps other virtio input
  // devices, such as tablets, from being published as keyboards.
  for (auto code : {kKeyEnter, kKeyA, kKeyCapsLock}) {
    auto byte = static_cast<size_t>(code / 8);
    if ((byte >= size) ||
        !(transport.readConfiguration8(kConfigData + byte) & (1u << (code % 8)))) {
      return false;
    }
  }

  return true;
}

void signalEvents(BoundDevice &device) {
  auto status = base::channelWrite(device.readyWrite.handle(), nullptr, 0, nullptr, 0);
  if ((status != SystemCallError::kSuccess) && (status != SystemCallError::kNotReady)) {
    base::logWarning("%s failed to signal keyboard input: %ld.", device.name.c_str(),
                     static_cast<long>(status));
  }
}

base::Task pump(base::Executor &executor, BoundDevice &device) {
  for (;;) {
    auto status = co_await base::Awaitable(executor, device.interrupt.handle());
    if (status != SystemCallError::kSuccess) {
      base::logError("Waiting for %s's interrupt failed with %ld.", device.name.c_str(),
                     static_cast<long>(status));
      co_return;
    }

    auto raised = device.transport->interruptStatus();
    if (raised) {
      device.transport->acknowledgeInterrupt(raised);
    }
    device.interrupt.acknowledge();

    // A completion that arrived as the device was reset for a suspend is dropped: its buffer is
    // offered again when resume lays the queue out afresh.
    if (device.suspended) {
      continue;
    }

    bool added = false;
    bool replenished = false;
    uint16_t descriptor = 0;
    uint32_t length = 0;
    while (device.queue.take(descriptor, length)) {
      if (descriptor >= device.descriptorSlots.size()) {
        device.transport->fail();
        base::logError("%s completed an unknown keyboard descriptor.", device.name.c_str());
        co_return;
      }

      auto slotIndex = device.descriptorSlots[descriptor];
      if (slotIndex >= device.slots.size()) {
        device.transport->fail();
        base::logError("%s completed an unassigned keyboard descriptor.", device.name.c_str());
        co_return;
      }

      auto &slot = device.slots[slotIndex];
      if ((length >= sizeof(VirtioEvent)) && (slot.event->type == kEventKey) &&
          (slot.event->value <= 2)) {
        auto key = translateKey(slot.event->code);
        if (key != ::Key::UNKNOWN) {
          if (device.events.size() == kBufferedEvents) {
            device.events.pop_front();
          }
          device.events.push_back({key, translateAction(slot.event->value)});
          added = true;
        }
      }

      uint16_t offered = 0;
      if (!device.queue.offer(slot.address, sizeof(VirtioEvent), true, offered)) {
        device.transport->fail();
        base::logError("%s could not replenish its keyboard queue.", device.name.c_str());
        co_return;
      }
      device.descriptorSlots[offered] = slotIndex;
      replenished = true;
    }

    if (replenished) {
      device.transport->notify(0);
    }
    if (added) {
      signalEvents(device);
    }
  }
}
// Takes the device from reset to running, with every event buffer offered: at bind, and again on
// waking from suspend, which reset it.
bool configure(BoundDevice &device, size_t extent) {
  device.transport->begin();
  if (device.onPci) {
    const char *reason = nullptr;
    if (!device.pci.useMessageInterrupt(device.bars, device.messageAddress, device.messageData,
                                        reason)) {
      base::logError("Could not allocate an interrupt for %s: %s.", device.name.c_str(), reason);
      return false;
    }
  }

  uint64_t settled = 0;
  if (!device.transport->negotiate(0, settled) || !supportsKeyboard(*device.transport)) {
    return false;
  }

  auto maximum = device.transport->queueSizeMax(0);
  auto size = maximum < kQueueSize ? maximum : kQueueSize;
  if (!size || (extent < kEventOffset + size * sizeof(VirtioEvent)) ||
      !device.queue.create(size, device.pool, device.poolAddress, kEventOffset)) {
    return false;
  }

  device.slots.resize(size);
  device.descriptorSlots.assign(size, size);
  for (size_t i = 0; i < size; ++i) {
    auto offset = kEventOffset + i * sizeof(VirtioEvent);
    device.slots[i] = {reinterpret_cast<VirtioEvent *>(device.pool + offset),
                       device.poolAddress + offset};
    uint16_t descriptor = 0;
    if (!device.queue.offer(device.slots[i].address, sizeof(VirtioEvent), true, descriptor)) {
      return false;
    }
    device.descriptorSlots[descriptor] = i;
  }

  device.transport->startQueue(0, size, device.queue.layout().descriptors,
                               device.queue.layout().driverRing, device.queue.layout().deviceRing);
  device.transport->finish();
  device.transport->notify(0);
  return true;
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
    auto server = std::make_unique<rpc::Keyboard::Server>(
        executor_, context.paramHandles.client.take(), service_);
    server->start();
    device_.callers.push_back(std::move(server));
    context.reply();
    co_return;
  }

  // Resets the device, which stops it writing events into memory while the machine sleeps.
  // Readers keep waiting for events, which resume to arrive.
  base::rpc::Handled suspend(SuspendContext context) override {
    device_.suspended = true;
    device_.transport->reset();
    context.reply();
    co_return;
  }

  base::rpc::Handled resume(ResumeContext context) override {
    device_.suspended = false;
    if (!configure(device_, device_.poolExtent)) {
      base::logError("%s did not start again after waking.", device_.name.c_str());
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

class VirtioKeyboard : public rpc::DriverProvider::Service {
public:
  explicit VirtioKeyboard(base::Executor &executor) : executor_(executor) {}

  base::rpc::Handled bind(BindContext context) override {
    auto description = context.params().getDevice();
    std::string name = description.getName().cStr();
    base::Channel transport = context.paramHandles.transport.take();
    auto device = std::make_unique<BoundDevice>();
    device->name = name;
    device->registers = base::Pageset(context.paramHandles.registers.release());
    device->interrupt = context.paramHandles.interrupt.take();
    device->dma = base::Pageset(context.paramHandles.dma.release());
    base::Channel told = context.paramHandles.manager.take();

    if (!device->registers.valid() || !device->dma.valid()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    bool onPci = false;
    for (auto identifier : description.getIdentifiers()) {
      std::string_view text = identifier.cStr();
      if (text.starts_with("pci:")) {
        onPci = true;
        break;
      }
    }

    const char *reason = nullptr;
    try {
      auto registers = mapRegisters(*device, description);
      if (!onPci) {
        if (!device->mmio.attach(registers, reason)) {
          context.fail(SystemCallError::kNotFound);
          co_return;
        }
        device->transport = &device->mmio;
      } else if (!device->pci.probe(registers, reason)) {
        context.fail(SystemCallError::kNotFound);
        co_return;
      }
    } catch (const std::exception &thrown) {
      base::logError("Could not map %s: %s.", name.c_str(), thrown.what());
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    if (onPci) {
      base::rpc::Client transport(executor_, std::move(told), rpc::DeviceManager::kInterfaceId);
      rpc::DeviceManager::Client manager(transport);
      transport.start();

      auto needed = device->pci.neededRegisters();
      for (unsigned bar = 0; bar < 6; ++bar) {
        if (!(needed & (1u << bar))) {
          continue;
        }

        auto request = manager.regionRequest();
        request.setIndex(1 + bar);
        auto response = co_await request.send();
        if (!response.ok()) {
          context.fail(SystemCallError::kNotFound);
          co_return;
        }

        try {
          auto offset = static_cast<size_t>(response.results().getOffset());
          auto extent = offset + static_cast<size_t>(response.results().getSize());
          auto rounded = (extent + kPageSize - 1) & ~(kPageSize - 1);
          device->regions.emplace_back(response.handles.pages.release());
          device->regionMappings.push_back(base::Vmar::reserve(kCurrentAddressSpace, rounded));
          auto mapped = device->regionMappings.back().map(
              device->regions.back(), rounded, MemoryPermissions::kReadWrite,
              MemoryCache::kStrongUncacheable, 0, device->regionMappings.back().start());
          device->bars[bar] = reinterpret_cast<volatile uint8_t *>(mapped) + offset;
        } catch (const std::exception &thrown) {
          base::logError("Could not map %s's register %u: %s.", name.c_str(), bar, thrown.what());
          context.fail(SystemCallError::kNotFound);
          co_return;
        }
      }

      if (!device->pci.attach(device->bars, reason)) {
        context.fail(SystemCallError::kNotFound);
        co_return;
      }
      device->transport = &device->pci;
      device->onPci = true;

      auto response = co_await manager.messageInterruptRequest().send();
      if (!response.ok()) {
        context.fail(SystemCallError::kNotFound);
        co_return;
      }
      device->interrupt = response.handles.interrupt.take();
      device->messageAddress = response.results().getAddress();
      device->messageData = response.results().getData();
      transport.stop();
    }

    if (!device->interrupt.valid() ||
        (device->transport->deviceId() != virtio::Transport::kDeviceInput)) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    try {
      if (!start(*device, description)) {
        device->transport->fail();
        context.fail(SystemCallError::kNotFound);
        co_return;
      }
    } catch (const std::exception &thrown) {
      base::logError("Could not start %s: %s.", name.c_str(), thrown.what());
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    executor_.spawn(pump(executor_, *device));
    auto pair = base::Channel::create();
    servers_.push_back(std::make_unique<KeyboardDeviceServer>(executor_, *device));
    device->providerServer = std::make_unique<rpc::DeviceProvider::Server>(
        executor_, std::move(pair.first), *servers_.back());
    device->providerServer->start();

    base::logInfo("Took %s: virtio keyboard from vendor %x, interrupt %u.", name.c_str(),
                  device->transport->vendorId(), description.getInterruptNumber());
    context.handles.provider = std::move(pair.second);
    devices_.push_back(std::move(device));
    context.reply();
    co_return;
  }

private:
  bool start(BoundDevice &device, ::Device::Reader description) {
    auto extent = static_cast<size_t>(description.getDmaSize());
    device.dmaMapping = base::Vmar::reserve(kCurrentAddressSpace, extent);
    device.pool = reinterpret_cast<uint8_t *>(
        device.dmaMapping.map(device.dma, extent, MemoryPermissions::kReadWrite,
                              MemoryCache::kWriteBack, 0, device.dmaMapping.start()));
    device.poolAddress = description.getDmaAddress();
    device.poolExtent = extent;

    auto signal = base::Channel::create();
    device.readyRead = std::move(signal.first);
    device.readyWrite = std::move(signal.second);
    return configure(device, extent);
  }

  base::Executor &executor_;
  std::vector<std::unique_ptr<BoundDevice>> devices_;
  std::vector<std::unique_ptr<KeyboardDeviceServer>> servers_;
};

class KeyboardProvider : public rpc::Provider::Service {
public:
  KeyboardProvider(base::Executor &executor, VirtioKeyboard &driver)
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
  VirtioKeyboard &driver_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace desktop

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

  desktop::VirtioKeyboard driver(executor);
  desktop::KeyboardProvider answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
  server.start();
  executor.run();
  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}

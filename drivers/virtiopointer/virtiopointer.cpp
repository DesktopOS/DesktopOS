/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Virtio pointer driver
 *   Desktop Drivers
 **********************************************************/
#include <virtio/pci.h>
#include <virtio/queue.h>
#include <virtio/transport.h>

#include <base/channel.h>
#include <base/device.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/interrupt.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/vmar.h>
#include <base/waiters.h>
#include <deque>
#include <device.capnp.h>
#include <device.rpc.h>
#include <exception>
#include <memory>
#include <pointer.capnp.h>
#include <pointer.rpc.h>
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

// The evdev event types and codes the virtio input specification uses. They stay inside the driver;
// callers see the transport-independent enums from pointer.capnp.
constexpr uint16_t kEventSync = 0;
constexpr uint16_t kEventKey = 1;
constexpr uint16_t kEventRelative = 2;
constexpr uint16_t kEventAbsolute = 3;

constexpr uint16_t kSyncReport = 0;
constexpr uint16_t kAbsoluteX = 0;
constexpr uint16_t kAbsoluteY = 1;
constexpr uint16_t kRelativeX = 0;
constexpr uint16_t kRelativeY = 1;
constexpr uint16_t kRelativeHorizontalWheel = 6;
constexpr uint16_t kRelativeWheel = 8;

constexpr uint16_t kButtonLeft = 0x110;
constexpr uint16_t kButtonRight = 0x111;
constexpr uint16_t kButtonMiddle = 0x112;
constexpr uint16_t kButtonSide = 0x113;
constexpr uint16_t kButtonExtra = 0x114;
constexpr uint16_t kButtonForward = 0x115;
constexpr uint16_t kButtonBack = 0x116;

constexpr uint8_t kConfigEventBits = 0x11;
constexpr uint8_t kConfigAbsoluteInfo = 0x12;
constexpr size_t kConfigSelect = 0;
constexpr size_t kConfigSubselect = 1;
constexpr size_t kConfigSize = 2;
constexpr size_t kConfigData = 8;

// Where the maximum is within the abs_info the device returns: min, max, fuzz, flat and resolution,
// four bytes each.
constexpr size_t kAbsoluteMaximum = kConfigData + 4;

// How many button changes one report may carry before the rest are dropped: five, the number of
// buttons this interface defines.
constexpr size_t kMaximumButtons = 5;

struct VirtioEvent {
  uint16_t type;
  uint16_t code;
  uint32_t value;
} __attribute__((packed));

static_assert(sizeof(VirtioEvent) == 8);

struct BufferedEvent {
  ::Motion motion = ::Motion::NONE;
  int32_t x = 0;
  int32_t y = 0;
  ::Button button = ::Button::NONE;
  ::ButtonAction action = ::ButtonAction::RELEASE;
  int32_t scrollVertical = 0;
  int32_t scrollHorizontal = 0;

  // When the interrupt that brought it arrived; see pointer.capnp.
  uint64_t time = 0;

  bool motionOnly() const {
    return button == ::Button::NONE && scrollVertical == 0 && scrollHorizontal == 0;
  }
};

// Events received since the last sync.
//
// The report is the unit rather than the event, since that is what the hardware produces: a
// movement and a button press in the same report happened together, and splitting them would invent
// an order.
struct Report {
  ::Motion motion = ::Motion::NONE;
  int32_t x = 0;
  int32_t y = 0;
  int32_t scrollVertical = 0;
  int32_t scrollHorizontal = 0;

  ::Button button[kMaximumButtons] = {};
  ::ButtonAction action[kMaximumButtons] = {};
  size_t buttons = 0;

  bool empty() const {
    return motion == ::Motion::NONE && !buttons && !scrollVertical && !scrollHorizontal;
  }
};

::Button translateButton(uint16_t code) {
  switch (code) {
  case kButtonLeft:
    return ::Button::LEFT;
  case kButtonRight:
    return ::Button::RIGHT;
  case kButtonMiddle:
    return ::Button::MIDDLE;
  // A mouse's side buttons are usually BTN_SIDE and BTN_EXTRA; BTN_BACK and BTN_FORWARD say the
  // same of devices that name them.
  case kButtonSide:
  case kButtonBack:
    return ::Button::BACK;
  case kButtonExtra:
  case kButtonForward:
    return ::Button::FORWARD;
  default:
    return ::Button::NONE;
  }
}

struct EventSlot {
  VirtioEvent *event = nullptr;
  uint64_t address = 0;
};

struct BoundDevice {
  explicit BoundDevice(base::Executor &executor) : ready(executor) {}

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
  // The kernel's record of the device, through which its message interrupt is allocated and
  // which holds its DMA pool.
  base::Device access;
  base::Interrupt interrupt;
  base::Pageset dma;
  base::Vmar dmaMapping;
  uint8_t *pool = nullptr;
  uint64_t poolAddress = 0;

  size_t poolExtent = 0;

  // Between suspend and resume, when the device is reset and its queue forgotten.
  bool suspended = false;

  // When the interrupt whose events are being read arrived.
  uint64_t arrived = 0;

  std::vector<EventSlot> slots;
  std::vector<size_t> descriptorSlots;
  std::deque<BufferedEvent> events;

  // Reads waiting for an event.
  base::Waiters ready;

  // The device's coordinate range. An absolute device reports in its own units and the compositor
  // scales them to its screen, so the range is reported rather than a pixel size.
  bool absolute = false;
  // Whether it reports a wheel's turns, vertical or horizontal.
  bool wheel = false;
  uint32_t axisWidth = 0;
  uint32_t axisHeight = 0;

  // The absolute device's last position, kept across reports, since a device that moved along one
  // axis sends only that axis.
  int32_t absoluteX = 0;
  int32_t absoluteY = 0;

  Report report;

  std::unique_ptr<rpc::DeviceProvider::Server> providerServer;
  std::vector<std::unique_ptr<rpc::Pointer::Server>> callers;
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

bool reportsCode(virtio::Transport &transport, uint16_t type, uint16_t code) {
  transport.writeConfiguration8(kConfigSelect, kConfigEventBits);
  transport.writeConfiguration8(kConfigSubselect, static_cast<uint8_t>(type));
  auto size = transport.readConfiguration8(kConfigSize);
  auto byte = static_cast<size_t>(code / 8);

  return (byte < size) && (transport.readConfiguration8(kConfigData + byte) & (1u << (code % 8)));
}

// One past the largest value an absolute axis produces.
uint32_t axisRange(virtio::Transport &transport, uint16_t axis) {
  transport.writeConfiguration8(kConfigSelect, kConfigAbsoluteInfo);
  transport.writeConfiguration8(kConfigSubselect, static_cast<uint8_t>(axis));
  if (transport.readConfiguration8(kConfigSize) < 20) {
    return 0;
  }

  auto maximum = transport.readConfiguration(kAbsoluteMaximum);
  return maximum == 0xffffffffu ? 0 : maximum + 1;
}

// Whether this is a pointing device, and which kind.
//
// A left button indicates a pointer and keeps keyboards from being published as pointers, the
// mirror of the letters-and-Caps-Lock check the keyboard driver uses to exclude tablets.
//
// Absolute is decided by the axes, not by whether the device sends relative events: a tablet
// reports its wheel as relative while its position is absolute, so checking for EV_REL would
// classify every tablet as a mouse.
bool supportsPointer(BoundDevice &device) {
  auto &transport = *device.transport;

  if (!reportsCode(transport, kEventKey, kButtonLeft)) {
    return false;
  }
  device.wheel = reportsCode(transport, kEventRelative, kRelativeWheel) ||
                 reportsCode(transport, kEventRelative, kRelativeHorizontalWheel);

  if (reportsCode(transport, kEventAbsolute, kAbsoluteX) &&
      reportsCode(transport, kEventAbsolute, kAbsoluteY)) {
    device.axisWidth = axisRange(transport, kAbsoluteX);
    device.axisHeight = axisRange(transport, kAbsoluteY);

    if (device.axisWidth && device.axisHeight) {
      device.absolute = true;
      return true;
    }

    // An absolute device whose range cannot be read from configuration space cannot be scaled to a
    // screen, so it is declined rather than guessed.
    return false;
  }

  return reportsCode(transport, kEventRelative, kRelativeX) &&
         reportsCode(transport, kEventRelative, kRelativeY);
}

void signalEvents(BoundDevice &device) { device.ready.notify(); }

void push(BoundDevice &device, const BufferedEvent &event) {
  // A reader only wants the current position, so an unread absolute position is replaced rather
  // than queued. Only absolute: a relative report is a distance, and dropping one would move the
  // pointer incorrectly.
  if (event.motion == ::Motion::ABSOLUTE && event.motionOnly() && !device.events.empty() &&
      device.events.back().motion == ::Motion::ABSOLUTE && device.events.back().motionOnly()) {
    device.events.back() = event;
    return;
  }

  if (device.events.size() == kBufferedEvents) {
    device.events.pop_front();
  }

  device.events.push_back(event);
}

// Converts events since the last sync into reports.
//
// One report, unless several buttons changed; then the motion goes with the first, since it
// happened once.
void flush(BoundDevice &device) {
  auto &report = device.report;
  if (report.empty()) {
    report = {};
    return;
  }

  if (report.motion == ::Motion::ABSOLUTE) {
    report.x = device.absoluteX;
    report.y = device.absoluteY;
  }

  for (size_t emitted = 0; emitted == 0 || emitted < report.buttons; ++emitted) {
    BufferedEvent event;
    event.time = device.arrived;

    if (emitted == 0) {
      event.motion = report.motion;
      event.x = report.x;
      event.y = report.y;
      event.scrollVertical = report.scrollVertical;
      event.scrollHorizontal = report.scrollHorizontal;
    }

    if (emitted < report.buttons) {
      event.button = report.button[emitted];
      event.action = report.action[emitted];
    }

    push(device, event);
  }

  report = {};
}

// Adds one evdev event to the report being built. True when the report is complete.
bool accept(BoundDevice &device, const VirtioEvent &event) {
  auto &report = device.report;
  auto value = static_cast<int32_t>(event.value);

  switch (event.type) {
  case kEventSync:
    return event.code == kSyncReport;

  case kEventAbsolute:
    if (event.code == kAbsoluteX) {
      device.absoluteX = value;
      report.motion = ::Motion::ABSOLUTE;
    } else if (event.code == kAbsoluteY) {
      device.absoluteY = value;
      report.motion = ::Motion::ABSOLUTE;
    }
    return false;

  case kEventRelative:
    if (event.code == kRelativeX) {
      report.x += value;
      report.motion = ::Motion::RELATIVE;
    } else if (event.code == kRelativeY) {
      report.y += value;
      report.motion = ::Motion::RELATIVE;
    } else if (event.code == kRelativeWheel) {
      report.scrollVertical += value;
    } else if (event.code == kRelativeHorizontalWheel) {
      report.scrollHorizontal += value;
    }
    return false;

  case kEventKey: {
    // Two is autorepeat, which buttons do not have.
    if (value > 1) {
      return false;
    }

    auto button = translateButton(event.code);
    if (button == ::Button::NONE || report.buttons == kMaximumButtons) {
      return false;
    }

    report.button[report.buttons] = button;
    report.action[report.buttons] = value ? ::ButtonAction::PRESS : ::ButtonAction::RELEASE;
    ++report.buttons;
    return false;
  }

  default:
    return false;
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
    device.arrived = device.interrupt.acknowledge();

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
        base::logError("%s completed an unknown pointer descriptor.", device.name.c_str());
        co_return;
      }

      auto slotIndex = device.descriptorSlots[descriptor];
      if (slotIndex >= device.slots.size()) {
        device.transport->fail();
        base::logError("%s completed an unassigned pointer descriptor.", device.name.c_str());
        co_return;
      }

      auto &slot = device.slots[slotIndex];
      if ((length >= sizeof(VirtioEvent)) && accept(device, *slot.event)) {
        flush(device);
        added = true;
      }

      uint16_t offered = 0;
      if (!device.queue.offer(slot.address, sizeof(VirtioEvent), true, offered)) {
        device.transport->fail();
        base::logError("%s could not replenish its pointer queue.", device.name.c_str());
        co_return;
      }
      device.descriptorSlots[offered] = slotIndex;
      replenished = true;
    }

    if (replenished) {
      device.transport->notify(0);
    }
    if (added && !device.events.empty()) {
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
  if (!device.transport->negotiate(0, settled) || !supportsPointer(device)) {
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

class PointerService : public rpc::Pointer::Service {
public:
  explicit PointerService(BoundDevice &device) : device_(device) {}

  // Every virtio pointer is the virtual machine's, so one identity serves each kind.
  base::rpc::Handled describe(DescribeContext context) override {
    auto absolute = device_.absolute;
    context.results().setKind(absolute ? ::PointerKind::TABLET : ::PointerKind::MOUSE);
    context.results().setIdentity(absolute ? "virtio:tablet" : "virtio:mouse");
    context.results().setName(absolute ? "Virtual tablet" : "Virtual mouse");
    context.results().setWidth(device_.axisWidth);
    context.results().setHeight(device_.axisHeight);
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
      events[i].setScrollHorizontal(event.scrollHorizontal);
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
    auto server = std::make_unique<rpc::Pointer::Server>(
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
  PointerService service_;
};

class VirtioPointer : public rpc::DriverProvider::Service {
public:
  explicit VirtioPointer(base::Executor &executor) : executor_(executor) {}

  base::rpc::Handled bind(BindContext context) override {
    auto description = context.params().getDevice();
    std::string name = description.getName().cStr();
    base::Channel transport = context.paramHandles.transport.take();
    auto device = std::make_unique<BoundDevice>(executor_);
    device->name = name;
    device->registers = base::Pageset(context.paramHandles.registers.release());
    device->interrupt = context.paramHandles.interrupt.take();
    device->dma = base::Pageset(context.paramHandles.dma.release());
    device->access = context.paramHandles.access.take();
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

      // For a PCI function, the interrupt is a message it sends rather than a wire it asserts.
      try {
        device->interrupt = base::InterruptRef::createMessage(
            device->access, device->messageAddress, device->messageData);
      } catch (const std::exception &) {
        context.fail(SystemCallError::kNotFound);
        co_return;
      }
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
    servers_.push_back(std::make_unique<PointerDeviceServer>(executor_, *device));
    device->providerServer = std::make_unique<rpc::DeviceProvider::Server>(
        executor_, std::move(pair.first), *servers_.back());
    device->providerServer->start();

    base::logInfo("Took %s: virtio %s pointer from vendor %x in %ux%u, interrupt %u.", name.c_str(),
                  device->absolute ? "absolute" : "relative", device->transport->vendorId(),
                  device->axisWidth, device->axisHeight, description.getInterruptNumber());
    context.handles.provider = std::move(pair.second);
    // configure() began with a reset, so nothing a driver before this one left the device doing
    // still runs.
    context.results().setReset(true);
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
    return configure(device, extent);
  }

  base::Executor &executor_;
  std::vector<std::unique_ptr<BoundDevice>> devices_;
  std::vector<std::unique_ptr<PointerDeviceServer>> servers_;
};

class PointerProvider : public rpc::Provider::Service {
public:
  PointerProvider(base::Executor &executor, VirtioPointer &driver)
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
  VirtioPointer &driver_;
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

  desktop::VirtioPointer driver(executor);
  desktop::PointerProvider answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
  server.start();
  executor.run();
  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}

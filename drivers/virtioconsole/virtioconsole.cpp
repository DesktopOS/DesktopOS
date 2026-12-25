/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Virtio console driver
 *   Desktop Drivers
 **********************************************************/
#include <virtio/pci.h>
#include <virtio/queue.h>
#include <virtio/transport.h>

#include <algorithm>
#include <base/channel.h>
#include <base/device.h>
#include <base/executor.h>
#include <base/interrupt.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/vmar.h>
#include <base/waiters.h>
#include <cstring>
#include <deque>
#include <device.capnp.h>
#include <device.rpc.h>
#include <memory>
#include <serial.capnp.h>
#include <serial.rpc.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <vector>

// A virtio console with the multiport feature: a device with named ports, each a byte stream to
// something outside the machine. QEMU's virtio-serial devices are this, and each `virtserialport`
// carries the name it was given. The driver publishes each named port as `virtio-console:<name>`
// with a SerialPort transport (drivers/serial.capnp), so the class driver for what is on the port,
// such as the Bluetooth driver for an H4 controller, finds it by name. Ports without a name, such
// as a `virtconsole`, are not published.
//
// The protocol is the virtio specification's console device (5.3): port 0 uses queues 0 and 1, the
// control messages queues 2 and 3, and port n queues 2n + 2 and 2n + 3.
namespace desktop::virtio_console {
namespace {
constexpr size_t kPageSize = 0x1000;
constexpr uint32_t kDeviceConsole = 3;
constexpr unsigned kFeatureMultiport = 1;

// The configuration's max_nr_ports, after cols and rows.
constexpr size_t kConfigurationPorts = 4;

// The ports this driver drives, port 0 included. A device offering more has the rest refused.
constexpr uint32_t kMaximumPorts = 4;
constexpr uint16_t kControlReceive = 2;
constexpr uint16_t kControlTransmit = 3;
constexpr uint16_t kQueues = 2 * kMaximumPorts + 2;

constexpr uint16_t kQueueSize = 8;
constexpr uint32_t kControlBufferSize = 256;
constexpr uint32_t kDataBufferSize = 2048;

// Bytes received and not yet read, past which the oldest are dropped.
constexpr size_t kHeldBytes = 64 * 1024;

// Control messages: a port, an event and a value, then for kPortName the name.
constexpr uint16_t kDeviceReady = 0;
constexpr uint16_t kDeviceAdd = 1;
constexpr uint16_t kDeviceRemove = 2;
constexpr uint16_t kPortReady = 3;
constexpr uint16_t kConsolePort = 4;
constexpr uint16_t kPortOpen = 6;
constexpr uint16_t kPortName = 7;
constexpr size_t kControlHeader = 8;

uint16_t receiveQueue(uint32_t port) { return port ? static_cast<uint16_t>(2 * port + 2) : 0; }
uint16_t transmitQueue(uint32_t port) { return static_cast<uint16_t>(receiveQueue(port) + 1); }

// The port a data queue belongs to; not for the control queues.
uint32_t portOf(uint16_t queue) { return queue < 2 ? 0 : (queue - 2) / 2; }

// One queue and the buffers it carries, which are all the same size. A receive queue keeps every
// buffer with the device; a transmit queue lends one per message.
struct Ring {
  virtio::Queue queue;
  uint16_t index = 0;
  uint8_t *buffers = nullptr;
  uint64_t bufferAddress = 0;
  uint32_t bufferSize = 0;
  uint16_t count = 0;
  bool receive = false;

  // Which buffer each descriptor head carries, and which transmit buffers the device holds.
  uint16_t bufferOf[kQueueSize] = {};
  bool busy[kQueueSize] = {};

  uint8_t *buffer(uint16_t which) const { return buffers + size_t{which} * bufferSize; }
  uint64_t address(uint16_t which) const { return bufferAddress + uint64_t{which} * bufferSize; }
  int free() const {
    for (uint16_t i = 0; i < count; ++i) {
      if (!busy[i]) {
        return i;
      }
    }
    return -1;
  }
};

struct Device;

struct Port {
  Port(base::Executor &executor) : readable(executor), writable(executor), writing(executor) {}

  uint32_t id = 0;
  Device *device = nullptr;
  bool added = false;
  // The device was reset by a suspend, and has yet to add the port again.
  bool returning = false;
  bool console = false;
  bool published = false;
  bool hostOpen = false;
  bool guestOpen = false;
  std::string name;

  std::deque<uint8_t> received;
  base::Waiters readable;
  base::Waiters writable;
  base::AsyncMutex writing;
  size_t dropped = 0;

  std::unique_ptr<rpc::SerialPort::Server> server;

  // Whether there is a port, if perhaps one that has yet to come back from a suspend.
  bool here() const;
};
} // namespace

namespace {
struct Device {
  explicit Device(base::Executor &executor) : controlWritable(executor) {
    for (uint32_t i = 0; i < kMaximumPorts; ++i) {
      ports.push_back(std::make_unique<Port>(executor));
      ports.back()->id = i;
      ports.back()->device = this;
    }
  }

  std::string name;
  virtio::Transport *transport = nullptr;
  virtio::MmioTransport mmio;
  virtio::PciTransport pci;
  std::vector<base::Pageset> regions;
  std::vector<base::Vmar> regionMappings;
  volatile uint8_t *bars[6] = {};
  bool onPci = false;
  uint64_t messageAddress = 0;
  uint32_t messageData = 0;

  base::Pageset registers;
  base::Vmar registerMapping;
  base::Device access;
  base::Interrupt interrupt;
  base::Pageset dma;
  base::Vmar dmaMapping;
  uint8_t *pool = nullptr;
  uint64_t poolAddress = 0;
  size_t poolSize = 0;

  Ring rings[kQueues];
  uint16_t queues = 0;
  base::Waiters controlWritable;
  bool online = false;
  bool suspended = false;

  std::vector<std::unique_ptr<Port>> ports;
  uint32_t node = 0;
  std::unique_ptr<base::rpc::Client> managerTransport;
  std::unique_ptr<rpc::DeviceManager::Client> manager;
  std::unique_ptr<rpc::DeviceProvider::Server> providerServer;
  std::vector<base::Channel> held;
};

bool Port::here() const { return device->online && (added || returning); }

uint8_t *mapRegisters(Device &device, ::Device::Reader description) {
  auto extent =
      static_cast<size_t>(description.getRegisterOffset() + description.getRegisterSize());
  auto rounded = (extent + kPageSize - 1) & ~(kPageSize - 1);
  device.registerMapping = base::Vmar::reserve(kCurrentAddressSpace, rounded);
  auto base = device.registerMapping.map(device.registers, rounded, MemoryPermissions::kReadWrite,
                                         MemoryCache::kStrongUncacheable, 0,
                                         device.registerMapping.start());
  return reinterpret_cast<uint8_t *>(base) + description.getRegisterOffset();
}

void offerReceive(Device &device, Ring &ring, uint16_t which) {
  uint16_t head = 0;
  if (ring.queue.offer(ring.address(which), ring.bufferSize, true, head)) {
    ring.bufferOf[head] = which;
  }
}

// Lays out every queue in the pool, page by page and then the buffers, and hands the receive
// queues' buffers to the device. False if the pool is too small.
bool layOut(Device &device) {
  size_t at = 0;
  for (uint16_t index = 0; index < device.queues; ++index) {
    auto &ring = device.rings[index];
    ring = Ring();
    ring.index = index;
    auto maximum = device.transport->queueSizeMax(index);
    if (!maximum) {
      continue;
    }
    ring.count = std::min<uint16_t>(maximum, kQueueSize);
    if ((at + kPageSize > device.poolSize) ||
        !ring.queue.create(ring.count, device.pool + at, device.poolAddress + at, kPageSize)) {
      return false;
    }
    at += kPageSize;
  }

  for (uint16_t index = 0; index < device.queues; ++index) {
    auto &ring = device.rings[index];
    if (!ring.count) {
      continue;
    }
    auto control = (index == kControlReceive) || (index == kControlTransmit);
    ring.bufferSize = control ? kControlBufferSize : kDataBufferSize;
    ring.receive = (index % 2) == 0;
    auto extent = size_t{ring.bufferSize} * ring.count;
    if (at + extent > device.poolSize) {
      return false;
    }
    ring.buffers = device.pool + at;
    ring.bufferAddress = device.poolAddress + at;
    at += extent;

    const auto &layout = ring.queue.layout();
    device.transport->startQueue(index, ring.count, layout.descriptors, layout.driverRing,
                                 layout.deviceRing);
  }
  return true;
}

// Sends one control message, waiting for a transmit buffer if all are with the device.
base::Task sendControl(Device &device, uint32_t port, uint16_t event, uint16_t value) {
  auto &ring = device.rings[kControlTransmit];
  int which = -1;
  while (device.online && ((which = ring.free()) < 0)) {
    co_await device.controlWritable;
  }
  if (!device.online) {
    co_return;
  }

  auto *message = ring.buffer(static_cast<uint16_t>(which));
  memcpy(message, &port, 4);
  memcpy(message + 4, &event, 2);
  memcpy(message + 6, &value, 2);
  uint16_t head = 0;
  if (ring.queue.offer(ring.address(static_cast<uint16_t>(which)), kControlHeader, false, head)) {
    ring.bufferOf[head] = static_cast<uint16_t>(which);
    ring.busy[which] = true;
    device.transport->notify(kControlTransmit);
  }
}

void publish(base::Executor &executor, Device &device, Port &port);

void control(base::Executor &executor, Device &device, const uint8_t *message, uint32_t length) {
  if (length < kControlHeader) {
    return;
  }
  uint32_t id = 0;
  uint16_t event = 0;
  uint16_t value = 0;
  memcpy(&id, message, 4);
  memcpy(&event, message + 4, 2);
  memcpy(&value, message + 6, 2);

  if (id >= kMaximumPorts) {
    if (event == kDeviceAdd) {
      base::logWarning("%s offered port %u; this driver drives %u.", device.name.c_str(), id,
                       kMaximumPorts);
      executor.spawn(sendControl(device, id, kPortReady, 0));
    }
    return;
  }

  auto &port = *device.ports[id];
  switch (event) {
  case kDeviceAdd:
    port.added = true;
    port.returning = false;
    port.writable.notify();
    executor.spawn(sendControl(device, id, kPortReady, 1));
    // A port a client already has open, as after a suspend reset the device, is opened again.
    if (port.guestOpen) {
      executor.spawn(sendControl(device, id, kPortOpen, 1));
    }
    break;
  case kDeviceRemove:
    port.added = false;
    base::logInfo("%s removed port %u.", device.name.c_str(), id);
    break;
  case kConsolePort:
    port.console = true;
    break;
  case kPortOpen:
    port.hostOpen = value != 0;
    break;
  case kPortName: {
    std::string name(reinterpret_cast<const char *>(message + kControlHeader),
                     length - kControlHeader);
    name.erase(std::find(name.begin(), name.end(), '\0'), name.end());
    if (!name.empty() && !port.published) {
      port.name = name;
      publish(executor, device, port);
    }
    break;
  }
  default:
    break;
  }
}

// Takes what the device finished with on every queue.
void drain(base::Executor &executor, Device &device) {
  for (uint16_t index = 0; index < device.queues; ++index) {
    auto &ring = device.rings[index];
    if (!ring.count) {
      continue;
    }

    uint16_t head = 0;
    uint32_t length = 0;
    bool freed = false;
    while (ring.queue.take(head, length)) {
      auto which = ring.bufferOf[head % kQueueSize];
      if (!ring.receive) {
        ring.busy[which] = false;
        freed = true;
        continue;
      }

      length = std::min(length, ring.bufferSize);
      if (index == kControlReceive) {
        control(executor, device, ring.buffer(which), length);
      } else {
        auto &port = *device.ports[portOf(index)];
        auto *bytes = ring.buffer(which);
        port.received.insert(port.received.end(), bytes, bytes + length);
        if (port.received.size() > kHeldBytes) {
          auto excess = port.received.size() - kHeldBytes;
          port.received.erase(port.received.begin(), port.received.begin() + excess);
          if (!port.dropped) {
            base::logWarning("%s dropped bytes from %s that nothing read.", device.name.c_str(),
                             port.name.c_str());
          }
          port.dropped += excess;
        }
        port.readable.notify();
      }
      offerReceive(device, ring, which);
      device.transport->notify(index);
    }

    if (freed) {
      if (index == kControlTransmit) {
        device.controlWritable.notify();
      } else {
        device.ports[portOf(index)]->writable.notify();
      }
    }
  }
}

// Takes the device from reset to running and asks it for its ports.
bool configure(base::Executor &executor, Device &device) {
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
  if (!device.transport->negotiate(uint64_t{1} << kFeatureMultiport, settled) ||
      !(settled & (uint64_t{1} << kFeatureMultiport))) {
    base::logError("%s has no named ports to offer.", device.name.c_str());
    return false;
  }

  auto offered = device.transport->readConfiguration(kConfigurationPorts);
  device.queues = static_cast<uint16_t>(2 * std::min(offered, kMaximumPorts) + 2);
  if (!layOut(device)) {
    base::logError("%s's queues do not fit in its memory.", device.name.c_str());
    return false;
  }
  for (uint16_t index = 0; index < device.queues; index += 2) {
    auto &ring = device.rings[index];
    for (uint16_t which = 0; which < ring.count; ++which) {
      offerReceive(device, ring, which);
    }
  }
  device.transport->finish();
  for (uint16_t index = 0; index < device.queues; index += 2) {
    if (device.rings[index].count) {
      device.transport->notify(index);
    }
  }

  device.online = true;
  executor.spawn(sendControl(device, 0, kDeviceReady, 1));
  return true;
}

base::Task serve(base::Executor &executor, Device &device) {
  while (device.online) {
    auto status = co_await base::Awaitable(executor, device.interrupt.handle());
    if (status != SystemCallError::kSuccess) {
      base::logError("Waiting for %s's interrupt failed (%ld).", device.name.c_str(),
                     static_cast<long>(status));
      break;
    }
    auto raised = device.transport->interruptStatus();
    if (raised) {
      device.transport->acknowledgeInterrupt(raised);
    }
    device.interrupt.acknowledge();
    if (!device.suspended) {
      drain(executor, device);
    }
  }
}
} // namespace

// One port, as the class driver for what is on it reaches it.
class PortService : public rpc::SerialPort::Service {
public:
  PortService(base::Executor &executor, Port &port) : executor_(executor), port_(port) {}

  base::rpc::Handled read(ReadContext context) override {
    open();
    while (port_.received.empty()) {
      if (!port_.here()) {
        context.fail(SystemCallError::kCanceled);
        co_return;
      }
      co_await port_.readable;
    }

    auto count = std::min<size_t>(context.params().getMaximum(), port_.received.size());
    auto data = context.results().initData(static_cast<unsigned>(count));
    std::copy(port_.received.begin(), port_.received.begin() + count, data.begin());
    port_.received.erase(port_.received.begin(), port_.received.begin() + count);
    context.reply();
    co_return;
  }

  base::rpc::Handled write(WriteContext context) override {
    open();
    auto held = co_await port_.writing.lock();
    auto &device = *port_.device;
    auto data = context.params().getData();
    auto index = transmitQueue(port_.id);
    auto &ring = device.rings[index];

    size_t at = 0;
    while (at < data.size()) {
      int which = -1;
      while (port_.here() && (!port_.added || device.suspended || ((which = ring.free()) < 0))) {
        co_await port_.writable;
      }
      if (!port_.here() || !ring.count) {
        context.fail(SystemCallError::kCanceled);
        co_return;
      }

      auto chunk = std::min<size_t>(data.size() - at, ring.bufferSize);
      memcpy(ring.buffer(static_cast<uint16_t>(which)), data.begin() + at, chunk);
      uint16_t head = 0;
      if (!ring.queue.offer(ring.address(static_cast<uint16_t>(which)),
                            static_cast<uint32_t>(chunk), false, head)) {
        context.fail(SystemCallError::kUnexpected);
        co_return;
      }
      ring.bufferOf[head] = static_cast<uint16_t>(which);
      ring.busy[which] = true;
      device.transport->notify(index);
      at += chunk;
    }

    // Replies once the device has taken every buffer, so a caller sending more than the queue holds
    // waits rather than queuing without bound.
    while (device.online &&
           std::any_of(ring.busy, ring.busy + ring.count, [](bool busy) { return busy; })) {
      co_await port_.writable;
    }
    context.reply();
    co_return;
  }

private:
  // A port is opened by its first use, which tells the device a program is listening.
  void open() {
    if (!port_.guestOpen) {
      port_.guestOpen = true;
      executor_.spawn(sendControl(*port_.device, port_.id, kPortOpen, 1));
    }
  }

  base::Executor &executor_;
  Port &port_;
};

namespace {
std::vector<std::unique_ptr<PortService>> portServices;

void publish(base::Executor &executor, Device &device, Port &port) {
  port.published = true;
  portServices.push_back(std::make_unique<PortService>(executor, port));
  auto pair = base::Channel::create();
  port.server = std::make_unique<rpc::SerialPort::Server>(executor, std::move(pair.first),
                                                          *portServices.back());
  port.server->start();

  executor.spawn([](Device &device, Port &port, base::Channel transport) -> base::Task {
    auto childName = device.name + "/port" + std::to_string(port.id);
    auto identifier = "virtio-console:" + port.name;
    auto request = device.manager->publishRequest();
    request.setParent(device.node);
    request.setName(childName.c_str());
    request.initIdentifiers(1).set(0, identifier.c_str());
    request.initRegisters(0);
    request.setInterruptNumber(0);
    request.setInterruptFlags(0);
    request.setMessageRequester(0xffffffffu);
    request.handles.transport = std::move(transport);
    auto response = co_await request.send();
    if (!response.ok()) {
      base::logError("Publishing %s failed with %ld.", childName.c_str(),
                     static_cast<long>(response.status()));
      co_return;
    }
    base::logInfo("%s is %s.", childName.c_str(), identifier.c_str());
  }(device, port, std::move(pair.second)));
}
} // namespace

// The console device itself. Opening it provides nothing, as with every bus: its ports are
// published as children.
class DeviceServer : public rpc::DeviceProvider::Service {
public:
  DeviceServer(base::Executor &executor, Device &device) : executor_(executor), device_(device) {}

  base::rpc::Handled connect(ConnectContext context) override {
    device_.held.emplace_back(context.paramHandles.client.take());
    context.reply();
    co_return;
  }

  // What the device has received is taken before the reset loses it.
  base::rpc::Handled suspend(SuspendContext context) override {
    drain(executor_, device_);
    device_.suspended = true;
    device_.transport->reset();
    context.reply();
    co_return;
  }

  // The device is reset, so its queues are laid out again and it adds its ports afresh. Reads and
  // writes that were waiting carry on once a port is added again, and a write whose bytes the
  // device had been given is over, since it takes them as they are given.
  base::rpc::Handled resume(ResumeContext context) override {
    for (auto &port : device_.ports) {
      port->returning = port->returning || port->added;
      port->added = false;
    }
    device_.online = false;
    device_.controlWritable.notify();
    auto configured = configure(executor_, device_);
    device_.suspended = false;
    for (auto &port : device_.ports) {
      port->writable.notify();
    }
    if (!configured) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }
    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  Device &device_;
};

class VirtioConsole : public rpc::DriverProvider::Service {
public:
  explicit VirtioConsole(base::Executor &executor) : executor_(executor) {}

  base::rpc::Handled bind(BindContext context) override {
    auto description = context.params().getDevice();
    std::string name = description.getName().cStr();

    auto device = std::make_unique<Device>(executor_);
    device->name = name;
    device->node = description.getNode();
    device->registers = base::Pageset(context.paramHandles.registers.release());
    device->interrupt = context.paramHandles.interrupt.take();
    device->dma = base::Pageset(context.paramHandles.dma.release());
    device->access = context.paramHandles.access.take();
    base::Channel told = context.paramHandles.manager.take();
    if (!device->registers.valid() || !device->dma.valid() || !told.valid()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto onPci = false;
    for (auto identifier : description.getIdentifiers()) {
      if (std::string_view(identifier.cStr()).starts_with("pci:")) {
        onPci = true;
        break;
      }
    }

    const char *reason = nullptr;
    try {
      auto registers = mapRegisters(*device, description);
      if (!onPci) {
        if (!device->mmio.attach(registers, reason)) {
          if (reason) {
            base::logDebug("Declining %s: %s.", name.c_str(), reason);
          }
          context.fail(SystemCallError::kNotFound);
          co_return;
        }
        device->transport = &device->mmio;
      } else if (!device->pci.probe(registers, reason)) {
        if (reason) {
          base::logDebug("Declining %s: %s.", name.c_str(), reason);
        }
        context.fail(SystemCallError::kNotFound);
        co_return;
      }
    } catch (const std::exception &thrown) {
      base::logError("Could not map %s: %s.", name.c_str(), thrown.what());
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    // An MMIO transport says what it is before anything else is needed. A PCI function's identifier
    // already did.
    if (!onPci && (device->transport->deviceId() != kDeviceConsole)) {
      base::logDebug("Declining %s: it is virtio device %u.", name.c_str(),
                     device->transport->deviceId());
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    device->managerTransport = std::make_unique<base::rpc::Client>(
        executor_, std::move(told), rpc::DeviceManager::kInterfaceId);
    device->manager = std::make_unique<rpc::DeviceManager::Client>(*device->managerTransport);
    device->managerTransport->start();

    if (onPci) {
      auto needed = device->pci.neededRegisters();
      for (unsigned bar = 0; bar < 6; ++bar) {
        if (!(needed & (1u << bar))) {
          continue;
        }
        auto request = device->manager->regionRequest();
        request.setIndex(1 + bar);
        auto response = co_await request.send();
        if (!response.ok()) {
          base::logWarning("Declining %s: register %u is missing.", name.c_str(), bar);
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
        base::logDebug("Declining %s: %s.", name.c_str(), reason);
        context.fail(SystemCallError::kNotFound);
        co_return;
      }
      device->transport = &device->pci;
      device->onPci = true;
      try {
        device->interrupt = base::InterruptRef::createMessage(
            device->access, device->messageAddress, device->messageData);
      } catch (const std::exception &thrown) {
        base::logDebug("Declining %s: it has no interrupt (%s).", name.c_str(), thrown.what());
        context.fail(SystemCallError::kNotFound);
        co_return;
      }
    }

    if (!device->interrupt.valid()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    try {
      device->poolSize = static_cast<size_t>(description.getDmaSize());
      device->dmaMapping = base::Vmar::reserve(kCurrentAddressSpace, device->poolSize);
      device->pool = reinterpret_cast<uint8_t *>(
          device->dmaMapping.map(device->dma, device->poolSize, MemoryPermissions::kReadWrite,
                                 MemoryCache::kWriteBack, 0, device->dmaMapping.start()));
      device->poolAddress = description.getDmaAddress();
      if (!configure(executor_, *device)) {
        device->transport->fail();
        context.fail(SystemCallError::kNotFound);
        co_return;
      }
    } catch (const std::exception &thrown) {
      base::logError("Could not start %s: %s.", name.c_str(), thrown.what());
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    servers_.push_back(std::make_unique<DeviceServer>(executor_, *device));
    auto pair = base::Channel::create();
    device->providerServer = std::make_unique<rpc::DeviceProvider::Server>(
        executor_, std::move(pair.first), *servers_.back());
    device->providerServer->start();

    base::logInfo("Took %s: virtio console with %u port(s).", name.c_str(),
                  device->transport->readConfiguration(kConfigurationPorts));
    context.handles.provider = std::move(pair.second);
    context.results().setReset(true);
    context.reply();

    // Every bus bind owes `enumerated`; the ports are published as the device names them.
    auto &bound = *device;
    devices_.push_back(std::move(device));
    co_await bound.manager->enumeratedRequest().send();
    executor_.spawn(serve(executor_, bound));
    co_return;
  }

private:
  base::Executor &executor_;
  std::vector<std::unique_ptr<Device>> devices_;
  std::vector<std::unique_ptr<DeviceServer>> servers_;
};

class Provider : public rpc::Provider::Service {
public:
  Provider(base::Executor &executor, VirtioConsole &driver)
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
  VirtioConsole &driver_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace desktop::virtio_console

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

  desktop::virtio_console::VirtioConsole driver(executor);
  desktop::virtio_console::Provider answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
  server.start();
  executor.run();
  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}

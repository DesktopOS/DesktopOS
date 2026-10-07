/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Virtio network driver
 *   Desktop Drivers
 **********************************************************/
#include "../ethernet/device.h"

#include <virtio/pci.h>
#include <virtio/queue.h>
#include <virtio/transport.h>

#include <algorithm>
#include <array>
#include <base/channel.h>
#include <base/error.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/interrupt.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/vmar.h>
#include <cstring>
#include <device.capnp.h>
#include <device.rpc.h>
#include <ethernet.capnp.h>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <unistd.h>
#include <vector>

namespace desktop::virtio_net {
namespace {
constexpr size_t kPageSize = 0x1000;

// The two queues of the first queue pair. Further pairs, the control queue and the offloads that
// need them are not negotiated.
constexpr uint16_t kReceiveQueue = 0;
constexpr uint16_t kTransmitQueue = 1;

// One descriptor per frame, so a queue of this size can hold every buffer of its direction at once
// and offering never fails. Devices offering fewer entries are declined.
constexpr uint16_t kQueueSize = 64;
constexpr uint32_t kReceiveBuffers = kQueueSize;
constexpr uint32_t kTransmitBuffers = kQueueSize;

// Two buffers per page, so none crosses a page boundary and each is physically contiguous in a pool
// of scattered pages.
constexpr uint32_t kBufferSize = 2048;
static_assert(kPageSize % kBufferSize == 0);

// The header the device reads before every transmitted frame and writes before every received one.
// With VERSION_1 it is always the 12-byte form that includes num_buffers. It shares the frame's
// buffer and descriptor, which is what `headroom` in Ethernet.info reports.
constexpr uint32_t kHeaderSize = 12;

// Where received frames start. The header occupies the 12 bytes before it, and the 14-byte Ethernet
// header that follows leaves the network header four-byte aligned.
constexpr uint32_t kReceiveOffset = 18;

// Device feature bits. Virtio 1.2, section 5.1.3.
constexpr unsigned kFeatureMtu = 3;
constexpr unsigned kFeatureMac = 5;
constexpr unsigned kFeatureStatus = 16;

// The device's configuration space. Read a byte at a time, since the transports offer 8- and
// 32-bit accessors and these fields are neither.
constexpr size_t kConfigurationMac = 0;
constexpr size_t kConfigurationStatus = 6;
constexpr size_t kConfigurationMtu = 10;
constexpr uint16_t kStatusLinkUp = 1;

class BoundDevice : public ethernet::Device {
public:
  BoundDevice(base::Executor &executor, std::string name)
      : Device(executor, std::move(name),
               {.receiveBuffers = kReceiveBuffers,
                .transmitBuffers = kTransmitBuffers,
                .bufferSize = kBufferSize,
                .receiveOffset = kReceiveOffset,
                .headroom = kHeaderSize}) {}

  // One of the two transports, used through the common interface. The bus is decided here and
  // nowhere else; everything below works the same either way.
  virtio::Transport *transport = nullptr;
  virtio::MmioTransport mmio;
  virtio::PciTransport pci;
  virtio::Queue receiveQueue;
  virtio::Queue transmitQueue;

  // The mapped windows a PCI function's capabilities named. Empty for an MMIO device, whose one
  // window is the one bind carried.
  std::vector<base::Pageset> regions;
  std::vector<base::Vmar> regionMappings;
  volatile uint8_t *bars[6] = {};

  // The interrupt programming the device needs, and whether its bus uses message-signaled
  // interrupts. Stored rather than applied on arrival, since a device reset clears the MSI-X
  // capability, so programming must follow the reset.
  bool onPci = false;
  uint64_t messageAddress = 0;
  uint32_t messageData = 0;

  base::Pageset registers;
  base::Vmar registerMapping;
  base::Interrupt interrupt;

  // The Device Manager's pool, holding only the two queues' rings, a page each. Frames are in the
  // pool the frame path shares with its client.
  base::Pageset dma;
  base::Vmar dmaMapping;
  uint8_t *rings = nullptr;
  uint64_t ringsAddress = 0;

  uint64_t features = 0;

  // Which buffer each queue entry carries, by the head descriptor the queue returned.
  std::array<uint32_t, kQueueSize> receiveHeads{};
  std::array<uint32_t, kQueueSize> transmitHeads{};

  bool configure();
  ::Ethernet::Link readLink();
  bool collect();

protected:
  // Offers a receive buffer to the device, header first. Cannot fail while the queue holds every
  // receive buffer.
  void post(uint32_t index, uint64_t physical) override {
    uint16_t head = 0;
    receiveQueue.offer(physical - kHeaderSize, kBufferSize - (kReceiveOffset - kHeaderSize), true,
                       head);
    receiveHeads[head] = index;
  }

  void posted() override { transport->notify(kReceiveQueue); }

  // No offloads are negotiated, so the header is all zeroes: no checksum to fill in, no
  // segmentation. Written here rather than trusted from the client.
  void send(uint32_t index, uint64_t physical, uint32_t offset, uint32_t length) override {
    auto start = offset - kHeaderSize;
    memset(buffer(index) + start, 0, kHeaderSize);

    uint16_t head = 0;
    transmitQueue.offer(physical + start, length + kHeaderSize, false, head);
    transmitHeads[head] = index;
  }

  void sent() override { transport->notify(kTransmitQueue); }

  // A reset is the only way to take back buffers a virtio network device holds.
  bool reclaim() override { return configure(); }

  base::Async<bool> suspendDevice() override {
    transport->reset();
    co_return true;
  }

  // The link may have changed while the machine slept, and the device sends no interrupt for how
  // it found it on waking.
  base::Async<bool> resumeDevice() override {
    if (!configure()) {
      co_return false;
    }

    setLink(readLink(), 0);
    co_return true;
  }

  void halt() override {
    transport->begin();
    transport->fail();
  }
};

// Maps a register window so accesses reach the device rather than a cache.
//
// kStrongUncacheable is Device-nGnRnE on aarch64, as transport registers require: no gathering,
// reordering or early write acknowledgement.
uint8_t *mapRegisters(BoundDevice &device, ::Device::Reader description) {
  auto extent =
      static_cast<size_t>(description.getRegisterOffset() + description.getRegisterSize());
  auto rounded = (extent + kPageSize - 1) & ~(kPageSize - 1);

  device.registerMapping = base::Vmar::reserve(kCurrentAddressSpace, rounded);
  auto base = device.registerMapping.map(device.registers, rounded, MemoryPermissions::kReadWrite,
                                         MemoryCache::kStrongUncacheable, 0,
                                         device.registerMapping.start());

  return reinterpret_cast<uint8_t *>(base) + description.getRegisterOffset();
}

uint16_t readConfiguration16(BoundDevice &device, size_t offset) {
  return static_cast<uint16_t>(device.transport->readConfiguration8(offset) |
                               (device.transport->readConfiguration8(offset + 1) << 8));
}

// Without the status feature the device cannot report its link, which the specification says
// means it is always up.
::Ethernet::Link BoundDevice::readLink() {
  if (!(features & (uint64_t{1} << kFeatureStatus))) {
    return ::Ethernet::Link::UP;
  }

  return (readConfiguration16(*this, kConfigurationStatus) & kStatusLinkUp)
             ? ::Ethernet::Link::UP
             : ::Ethernet::Link::DOWN;
}

// Everything between reset and ready: features, message interrupt programming and both queues,
// empty. Called at bind and again to stop the device using a pool that is about to be revoked.
bool BoundDevice::configure() {
  transport->begin();

  // After the reset, not before: a device reset clears the MSI-X capability.
  if (onPci) {
    const char *reason = nullptr;
    if (!pci.useMessageInterrupt(bars, messageAddress, messageData, reason)) {
      base::logError("Could not program %s's interrupt: %s.", name().c_str(), reason);
      return false;
    }
  }

  auto wanted =
      (uint64_t{1} << kFeatureMtu) | (uint64_t{1} << kFeatureMac) | (uint64_t{1} << kFeatureStatus);
  if (!transport->negotiate(wanted, features)) {
    base::logError("Feature negotiation with %s failed.", name().c_str());
    return false;
  }

  for (auto queue : {kReceiveQueue, kTransmitQueue}) {
    if (transport->queueSizeMax(queue) < kQueueSize) {
      base::logError("%s's queue %u is smaller than %u entries.", name().c_str(), queue,
                     kQueueSize);
      return false;
    }
  }

  if (!receiveQueue.create(kQueueSize, rings, ringsAddress, kPageSize) ||
      !transmitQueue.create(kQueueSize, rings + kPageSize, ringsAddress + kPageSize, kPageSize)) {
    base::logError("%s's queues do not fit in a page each.", name().c_str());
    return false;
  }

  for (auto [queue, ring] :
       {std::pair{kReceiveQueue, &receiveQueue}, {kTransmitQueue, &transmitQueue}}) {
    transport->startQueue(queue, kQueueSize, ring->layout().descriptors, ring->layout().driverRing,
                          ring->layout().deviceRing);
  }

  transport->finish();
  return true;
}

// Reports completions to the frame path: received frames, and sent buffers. A completion naming a
// buffer the device was not given means the device or the driver lost track, and nothing after it
// can be trusted.
bool BoundDevice::collect() {
  uint16_t head = 0;
  uint32_t length = 0;
  auto reposted = false;

  while (receiveQueue.take(head, length)) {
    auto index = receiveHeads[head % kQueueSize];

    // A frame too short to have an Ethernet header, or longer than the buffer, is dropped by
    // offering the buffer again.
    if (length < kHeaderSize + ethernet::kHeaderSize ||
        length > kBufferSize - (kReceiveOffset - kHeaderSize)) {
      if (!repost(index)) {
        return false;
      }
      reposted = true;
      continue;
    }

    if (!completeReceive(index, length - kHeaderSize)) {
      return false;
    }
  }

  while (transmitQueue.take(head, length)) {
    if (!completeTransmit(transmitHeads[head % kQueueSize])) {
      return false;
    }
  }

  if (reposted) {
    transport->notify(kReceiveQueue);
  }

  return true;
}

// Services the interrupt for the device's lifetime. The order is the one drivers/README.md gives:
// quiet the device, acknowledge the kernel object, then read the work.
base::Task pump(BoundDevice &device) {
  while (!device.dead()) {
    auto status = co_await base::Awaitable(device.executor(), device.interrupt.handle());
    if (device.dead()) {
      co_return;
    }

    if (status != SystemCallError::kSuccess) {
      base::logError("Waiting for %s's interrupt failed (%ld).", device.name().c_str(),
                     static_cast<long>(status));
      device.shutdown();
      co_return;
    }

    auto raised = device.transport->interruptStatus();
    device.transport->acknowledgeInterrupt(raised);
    device.interrupt.acknowledge();

    if (raised & virtio::Transport::kInterruptConfigurationChanged) {
      device.setLink(device.readLink(), 0);
    }

    if (!device.collect()) {
      base::logError("%s completed a buffer it was not given.", device.name().c_str());
      device.shutdown();
      co_return;
    }
  }
}

class VirtioNet : public rpc::DriverProvider::Service {
public:
  explicit VirtioNet(base::Executor &executor) : executor_(executor) {}

  base::rpc::Handled bind(BindContext context) override {
    auto description = context.params().getDevice();
    std::string name = description.getName().cStr();
    base::Channel transport = context.paramHandles.transport.take();

    // Claimed first, so every exit path closes them; a decline leaves nothing behind.
    auto device = std::make_unique<BoundDevice>(executor_, name);
    device->registers = base::Pageset(base::PagesetRef(
        context.paramHandles.registers.release(),
        static_cast<size_t>(description.getRegisterOffset() + description.getRegisterSize())));
    device->interrupt = context.paramHandles.interrupt.take();
    device->dma = base::Pageset(base::PagesetRef(context.paramHandles.dma.release(),
                                                 static_cast<size_t>(description.getDmaSize())));
    base::Channel told = context.paramHandles.manager.take();

    if (!device->registers.valid() || !device->dma.valid() ||
        description.getDmaSize() < 2 * kPageSize) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    // Which bus the device is on, which decides how it is reached. An MMIO transport's registers
    // are in the window bind named; a PCI function's window is its configuration space, and
    // everything else must be read from there.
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
        // An empty transport is normal: the virt board publishes 32 regardless of what is
        // attached.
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

    // A PCI function's registers are wherever its capabilities say, not where bind pointed. Each is
    // requested by the number its capability gives.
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
          base::logWarning("Declining %s: register %u is missing.", name.c_str(), bar);
          context.fail(SystemCallError::kNotFound);
          co_return;
        }

        try {
          auto offset = static_cast<size_t>(response.results().getOffset());
          auto extent = offset + static_cast<size_t>(response.results().getSize());
          auto rounded = (extent + kPageSize - 1) & ~(kPageSize - 1);

          device->regions.emplace_back(base::PagesetRef(response.handles.pages.release(), rounded));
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

      // The manager allocates the vector, since that requires authority; this programs the device
      // with it, since those are the device's own registers.
      auto request = manager.messageInterruptRequest();
      auto response = co_await request.send();
      if (!response.ok()) {
        base::logDebug("Declining %s: it has no interrupt (%ld).", name.c_str(),
                       static_cast<long>(response.status()));
        context.fail(SystemCallError::kNotFound);
        co_return;
      }

      device->interrupt = response.handles.interrupt.take();
      device->messageAddress = response.results().getAddress();
      device->messageData = response.results().getData();

      transport.stop();
    }

    if (!device->interrupt.valid()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    if (device->transport->deviceId() != virtio::Transport::kDeviceNetwork) {
      base::logDebug("Declining %s: it is virtio device %u.", name.c_str(),
                     device->transport->deviceId());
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

    auto provider = device->serve();

    auto &mac = device->address;
    base::logInfo("Took %s: address %02x:%02x:%02x:%02x:%02x:%02x, MTU %u, link %s.", name.c_str(),
                  mac[0], mac[1], mac[2], mac[3], mac[4], mac[5], device->mtu,
                  device->readLink() == ::Ethernet::Link::UP ? "up" : "down");

    executor_.spawn(pump(*device));

    context.handles.provider = std::move(provider);
    devices_.push_back(std::move(device));
    context.reply();
    co_return;
  }

private:
  // Maps the rings, configures the device and reads what it reports about itself.
  bool start(BoundDevice &device, ::Device::Reader description) {
    auto extent = static_cast<size_t>(description.getDmaSize());
    device.dmaMapping = base::Vmar::reserve(kCurrentAddressSpace, extent);
    device.rings = reinterpret_cast<uint8_t *>(
        device.dmaMapping.map(device.dma, extent, MemoryPermissions::kReadWrite,
                              MemoryCache::kWriteBack, 0, device.dmaMapping.start()));
    device.ringsAddress = description.getDmaAddress();

    if (!device.configure()) {
      return false;
    }

    if (device.features & (uint64_t{1} << kFeatureMac)) {
      for (size_t index = 0; index < sizeof(device.address); ++index) {
        device.address[index] = device.transport->readConfiguration8(kConfigurationMac + index);
      }
    } else {
      // A device without an address of its own accepts whatever the driver sends from. A random
      // one, marked locally administered and unicast.
      if (getentropy(device.address, sizeof(device.address))) {
        base::logError("No random address for %s.", device.name().c_str());
        return false;
      }
      device.address[0] = static_cast<uint8_t>((device.address[0] & ~1u) | 2u);
    }

    if (device.features & (uint64_t{1} << kFeatureMtu)) {
      device.mtu = readConfiguration16(device, kConfigurationMtu);
    }

    // The buffers hold one frame each, with no merging, so a larger MTU cannot be received.
    device.mtu = std::min(device.mtu, kBufferSize - kReceiveOffset - ethernet::kHeaderSize);

    device.startLink(device.readLink(), 0);
    return true;
  }

  base::Executor &executor_;
  std::vector<std::unique_ptr<BoundDevice>> devices_;
};

// Called by the Loader when the Device Manager opens the name this process declares.
class ProviderImplementation : public rpc::Provider::Service {
public:
  ProviderImplementation(base::Executor &executor, VirtioNet &driver)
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
  VirtioNet &driver_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace
} // namespace desktop::virtio_net

int main(int, char *[], char *[]) {
  using namespace desktop;

  auto provider = base::providerChannel();
  if (!provider.isValid()) {
    base::logWarning("Not started as a service.");
    return 1;
  }

  base::Executor executor;
  if (!executor.valid()) {
    base::logWarning("Could not create an executor.");
    return 1;
  }

  virtio_net::VirtioNet driver(executor);
  virtio_net::ProviderImplementation answering(executor, driver);
  rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
  server.start();

  executor.run();

  base::logError("Executor returned unexpectedly.");
  return 1;
}

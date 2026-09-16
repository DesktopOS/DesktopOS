/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Virtio entropy driver
 *   Desktop Drivers
 **********************************************************/
#include <virtio/pci.h>
#include <virtio/queue.h>
#include <virtio/transport.h>

#include <algorithm>
#include <base/channel.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/interrupt.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/system/random.h>
#include <base/vmar.h>
#include <device.capnp.h>
#include <device.rpc.h>
#include <entropy.capnp.h>
#include <entropy.rpc.h>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <vector>

namespace {
constexpr size_t kPageSize = 0x1000;

// The queue this asks for, bounded well below what any device offers. One request is outstanding at
// a time here, so the ring exists to be a ring and not to hold a backlog.
constexpr uint16_t kQueueSize = 8;

// Where in the pool the rings stop and the bytes begin. A page, which is far more than the rings of
// eight descriptors need and keeps the two from sharing a cache line for no reason.
constexpr size_t kBufferOffset = kPageSize;

// The most one read returns. A caller that wants more asks again; a device that has less gives
// less.
constexpr uint32_t kMaxRead = 1024;

// One device this driver took.
struct BoundDevice {
  std::string name;

  // One of the two, held by the interface the driver actually uses. Which bus a device is on is
  // settled here and nowhere else: everything below this line reads the same either way.
  desktop::virtio::Transport *transport = nullptr;
  desktop::virtio::MmioTransport mmio;
  desktop::virtio::PciTransport pci;
  desktop::virtio::Queue queue;

  // The windows a PCI function's capabilities named, mapped. Empty for an MMIO device, which has
  // one window and it is the one bind carried.
  std::vector<desktop::base::Pageset> regions;
  std::vector<desktop::base::Vmar> regionMappings;
  volatile uint8_t *bars[6] = {};

  // What the device has to be programmed with to raise its interrupt, and whether it is on a bus
  // where that is how interrupts happen. Kept rather than used where they arrive: a device reset
  // clears the MSI-X capability, so the programming has to come after one.
  bool onPci = false;
  uint64_t messageAddress = 0;
  uint32_t messageData = 0;

  desktop::base::Pageset registers;
  desktop::base::Vmar registerMapping;
  desktop::base::Interrupt interrupt;
  desktop::base::Pageset dma;
  desktop::base::Vmar dmaMapping;

  uint8_t *buffer = nullptr;
  uint64_t bufferAddress = 0;
  size_t bufferSize = 0;

  // Set while a request is on the queue. The device fills whatever buffer it is given and there is
  // no ordering between callers, so serialising costs nothing that matters and means the ring never
  // has to say which completion belongs to whom.
  bool busy = false;

  desktop::base::Channel provider;
  std::unique_ptr<desktop::rpc::DeviceProvider::Server> providerServer;
  std::vector<std::unique_ptr<desktop::rpc::Entropy::Server>> callers;
};

// What a driver does with a register window: maps it so that reads and writes reach the device
// rather than a cache.
//
// kStrongUncacheable is Device-nGnRnE on aarch64, which is what a transport's registers want: no
// gathering, no reordering, no early write acknowledgement. A write-back mapping of these would let
// the processor merge two register writes into one wider access the device does not implement, and
// hold a status read that the driver is spinning on.
uint8_t *mapRegisters(BoundDevice &device, ::Device::Reader description) {
  auto extent =
      static_cast<size_t>(description.getRegisterOffset() + description.getRegisterSize());
  auto rounded = (extent + kPageSize - 1) & ~(kPageSize - 1);

  device.registerMapping = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, rounded);
  auto base = device.registerMapping.map(
      device.registers, rounded, desktop::MemoryPermissions::kReadWrite,
      desktop::MemoryCache::kStrongUncacheable, 0, device.registerMapping.start());

  return reinterpret_cast<uint8_t *>(base) + description.getRegisterOffset();
}

// Puts the buffer on the queue for `wanted` bytes and tells the device. False when the queue is
// full or a request is already outstanding.
bool offer(BoundDevice &device, uint32_t wanted) {
  if (device.busy) {
    return false;
  }

  uint16_t descriptor = 0;
  if (!device.queue.offer(device.bufferAddress, wanted, true, descriptor)) {
    return false;
  }

  device.busy = true;
  device.transport->notify(0);
  return true;
}

// What to do each time the interrupt arrives: quiet the device, then take a completion if there is
// one. True when the request finished, with `filled` holding how much of the buffer the device
// wrote, at most `wanted`.
//
// The device is told first and the kernel second. The device goes on asserting the line until its
// interrupt status is acknowledged, so acknowledging the object first would unmask a line that is
// still raised and arrive straight back here.
bool collect(BoundDevice &device, uint32_t wanted, uint32_t &filled) {
  auto raised = device.transport->interruptStatus();
  if (raised) {
    device.transport->acknowledgeInterrupt(raised);
  }

  device.interrupt.acknowledge();

  uint16_t completed = 0;
  if (!device.queue.take(completed, filled)) {
    return false;
  }

  filled = std::min(filled, wanted);
  device.busy = false;
  return true;
}

// Bytes given to the kernel's generator when a device is bound. See kernel/random.md.
constexpr uint32_t kSeedBytes = 64;

// Reads kSeedBytes from the device and adds them to the kernel's generator, once. On a board with
// no other source this is what lets a program's getentropy return.
desktop::base::Task seedKernel(desktop::base::Executor &executor, BoundDevice &device) {
  auto wanted = static_cast<uint32_t>(std::min<size_t>(kSeedBytes, device.bufferSize));
  if (!offer(device, wanted)) {
    desktop::base::logError("Could not ask %s for a seed.", device.name.c_str());
    co_return;
  }

  uint32_t filled = 0;
  for (;;) {
    auto status = co_await desktop::base::Awaitable(executor, device.interrupt.handle());
    if (status != desktop::SystemCallError::kSuccess) {
      device.busy = false;
      desktop::base::logError("%s stopped interrupting (%ld).", device.name.c_str(),
                              static_cast<long>(status));
      co_return;
    }

    if (collect(device, wanted, filled)) {
      break;
    }
  }

  auto added = desktop::base::randomAdd(desktop::base::systemHandle(), device.buffer, filled);
  if (added != desktop::SystemCallError::kSuccess) {
    desktop::base::logError("The kernel refused %s's seed (%ld).", device.name.c_str(),
                            static_cast<long>(added));
  }
}
} // namespace

// What a caller gets when it opens an entropy device.
class EntropyService : public desktop::rpc::Entropy::Service {
public:
  EntropyService(desktop::base::Executor &executor, BoundDevice &device)
      : executor_(executor), device_(device) {}

  desktop::base::rpc::Handled read(ReadContext context) override {
    auto wanted = context.params().getCount();
    if (!wanted) {
      context.results().initData(0);
      context.reply();
      co_return;
    }

    if (wanted > kMaxRead) {
      wanted = kMaxRead;
    }

    if (wanted > device_.bufferSize) {
      wanted = static_cast<uint32_t>(device_.bufferSize);
    }

    // One request at a time, and a caller that arrives during another is told to ask again.
    if (!offer(device_, wanted)) {
      context.fail(desktop::SystemCallError::kNotReady);
      co_return;
    }

    // Waiting for the device the same way this program waits for anything: the interrupt is an
    // object, and awaiting it is awaiting an object. Nothing here knows it is an interrupt.
    uint32_t filled = 0;

    for (;;) {
      auto status = co_await desktop::base::Awaitable(executor_, device_.interrupt.handle());
      if (status != desktop::SystemCallError::kSuccess) {
        device_.busy = false;
        context.fail(status);
        co_return;
      }

      if (collect(device_, wanted, filled)) {
        break;
      }
    }

    auto data = context.results().initData(filled);
    memcpy(data.begin(), device_.buffer, filled);
    context.reply();
    co_return;
  }

private:
  desktop::base::Executor &executor_;
  BoundDevice &device_;
};

// The manager's end: one connect per caller, each getting a server of its own on the channel it
// was handed.
class DeviceServer : public desktop::rpc::DeviceProvider::Service {
public:
  DeviceServer(desktop::base::Executor &executor, BoundDevice &device)
      : executor_(executor), device_(device), service_(executor, device) {}

  desktop::base::rpc::Handled connect(ConnectContext context) override {
    auto server = std::make_unique<desktop::rpc::Entropy::Server>(
        executor_, context.paramHandles.client, service_);
    server->start();
    device_.callers.push_back(std::move(server));

    context.reply();
    co_return;
  }

private:
  desktop::base::Executor &executor_;
  BoundDevice &device_;
  EntropyService service_;
};

class VirtioEntropy : public desktop::rpc::DriverProvider::Service {
public:
  explicit VirtioEntropy(desktop::base::Executor &executor) : executor_(executor) {}

  desktop::base::rpc::Handled bind(BindContext context) override {
    auto description = context.params().getDevice();
    std::string name = description.getName().cStr();
    desktop::base::Channel transport{desktop::base::ChannelRef(context.paramHandles.transport)};

    // Claimed first, so that every way out of here closes them. A decline leaves nothing behind:
    // the handles moved into this table when the message arrived, and the interrupt's line stays
    // held until this process closes it.
    auto device = std::make_unique<BoundDevice>();
    device->name = name;
    device->registers = desktop::base::Pageset(desktop::base::PagesetRef(
        context.paramHandles.registers,
        static_cast<size_t>(description.getRegisterOffset() + description.getRegisterSize())));
    device->interrupt =
        desktop::base::Interrupt{desktop::base::InterruptRef(context.paramHandles.interrupt)};
    device->dma = desktop::base::Pageset(desktop::base::PagesetRef(
        context.paramHandles.dma, static_cast<size_t>(description.getDmaSize())));
    desktop::base::Channel told{desktop::base::ChannelRef(context.paramHandles.manager)};

    if (!device->registers.valid() || !device->dma.valid()) {
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }

    // Which bus this is on, which is the one thing about a device that decides how it is reached.
    // A transport carried a wire and its registers in the window bind named; a PCI function's
    // window is its configuration space, and everything else about it has to be read out of there.
    auto onPci = false;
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
          // An empty transport is the ordinary answer, not a fault. The virt board publishes
          // thirty-two of them whatever is plugged in, and which device is in one can only be
          // learned by mapping it and reading the register that says.
          if (reason) {
            desktop::base::logDebug("Declining %s: %s.", name.c_str(), reason);
          }

          context.fail(desktop::SystemCallError::kNotFound);
          co_return;
        }

        device->transport = &device->mmio;
      } else if (!device->pci.probe(registers, reason)) {
        if (reason) {
          desktop::base::logDebug("Declining %s: %s.", name.c_str(), reason);
        }

        context.fail(desktop::SystemCallError::kNotFound);
        co_return;
      }
    } catch (const std::exception &thrown) {
      desktop::base::logError("Could not map %s: %s.", name.c_str(), thrown.what());
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }

    // A PCI function's registers are wherever its capabilities said, which is not where bind
    // pointed. Each is asked for by the number the capability gave, which is why the bus driver
    // publishes a window per base address register including the empty ones.
    if (onPci) {
      desktop::base::rpc::Client transport(executor_, told.handle(),
                                           desktop::rpc::DeviceManager::kInterfaceId);
      desktop::rpc::DeviceManager::Client manager(transport);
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
          desktop::base::logWarning("Declining %s: register %u is not there.", name.c_str(), bar);
          context.fail(desktop::SystemCallError::kNotFound);
          co_return;
        }

        try {
          auto offset = static_cast<size_t>(response.results().getOffset());
          auto extent = offset + static_cast<size_t>(response.results().getSize());
          auto rounded = (extent + kPageSize - 1) & ~(kPageSize - 1);

          device->regions.emplace_back(desktop::base::PagesetRef(response.handles.pages, rounded));
          device->regionMappings.push_back(
              desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, rounded));

          auto mapped = device->regionMappings.back().map(
              device->regions.back(), rounded, desktop::MemoryPermissions::kReadWrite,
              desktop::MemoryCache::kStrongUncacheable, 0, device->regionMappings.back().start());

          device->bars[bar] = reinterpret_cast<volatile uint8_t *>(mapped) + offset;
        } catch (const std::exception &thrown) {
          desktop::base::logError("Could not map %s's register %u: %s.", name.c_str(), bar,
                                  thrown.what());
          context.fail(desktop::SystemCallError::kNotFound);
          co_return;
        }
      }

      if (!device->pci.attach(device->bars, reason)) {
        desktop::base::logDebug("Declining %s: %s.", name.c_str(), reason);
        context.fail(desktop::SystemCallError::kNotFound);
        co_return;
      }

      device->transport = &device->pci;
      device->onPci = true;

      // The interrupt, which for a PCI function is a message it sends rather than a wire it holds
      // up. The manager allocates the vector, because that is authority; this programs the device
      // with it, because those are the device's own registers.
      auto request = manager.messageInterruptRequest();
      auto response = co_await request.send();
      if (!response.ok()) {
        desktop::base::logDebug("Declining %s: it has no interrupt (%ld).", name.c_str(),
                                static_cast<long>(response.status()));
        context.fail(desktop::SystemCallError::kNotFound);
        co_return;
      }

      device->interrupt =
          desktop::base::Interrupt{desktop::base::InterruptRef(response.handles.interrupt)};
      device->messageAddress = response.results().getAddress();
      device->messageData = response.results().getData();

      transport.stop();
    }

    if (!device->interrupt.valid()) {
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }

    if (device->transport->deviceId() != desktop::virtio::Transport::kDeviceEntropy) {
      desktop::base::logDebug("Declining %s: it is virtio device %u.", name.c_str(),
                              device->transport->deviceId());
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }

    try {
      if (!start(*device, description)) {
        device->transport->fail();
        context.fail(desktop::SystemCallError::kNotFound);
        co_return;
      }
    } catch (const std::exception &thrown) {
      desktop::base::logError("Could not start %s: %s.", name.c_str(), thrown.what());
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }

    auto pair = desktop::base::Channel::create();
    device->provider = std::move(pair.first);

    servers_.push_back(std::make_unique<DeviceServer>(executor_, *device));
    device->providerServer = std::make_unique<desktop::rpc::DeviceProvider::Server>(
        executor_, device->provider.handle(), *servers_.back());
    device->providerServer->start();

    desktop::base::logInfo("Took %s: virtio device %u from vendor %x, interrupt %u.", name.c_str(),
                           device->transport->deviceId(), device->transport->vendorId(),
                           description.getInterruptNumber());

    executor_.spawn(seedKernel(executor_, *device));

    context.handles.provider = pair.second.release();
    devices_.push_back(std::move(device));
    context.reply();
    co_return;
  }

private:
  // Everything between reset and ready: features settled, one queue laid out in memory the device
  // can reach, and the buffer it will fill.
  bool start(BoundDevice &device, ::Device::Reader description) {
    auto extent = static_cast<size_t>(description.getDmaSize());

    device.dmaMapping = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, extent);
    auto base = reinterpret_cast<uint8_t *>(
        device.dmaMapping.map(device.dma, extent, desktop::MemoryPermissions::kReadWrite,
                              desktop::MemoryCache::kWriteBack, 0, device.dmaMapping.start()));

    device.transport->begin();

    // After the reset and not before it. A device reset clears the MSI-X capability -- the enable
    // bit and every table entry with it -- so a function programmed before begin() is one that
    // quietly falls back to asserting a pin, which on this machine is a wire nothing routes.
    if (device.onPci) {
      const char *reason = nullptr;
      if (!device.pci.useMessageInterrupt(device.bars, device.messageAddress, device.messageData,
                                          reason)) {
        desktop::base::logError("%s could not be given an interrupt: %s.", device.name.c_str(),
                                reason);
        return false;
      }
    }

    // Nothing beyond the version bit. An entropy device defines no features of its own, so what is
    // being agreed here is only that both sides are speaking virtio 1.
    uint64_t settled = 0;
    if (!device.transport->negotiate(0, settled)) {
      desktop::base::logError("Could not agree on features with %s.", device.name.c_str());
      return false;
    }

    auto maximum = device.transport->queueSizeMax(0);
    if (!maximum) {
      desktop::base::logError("%s has no request queue.", device.name.c_str());
      return false;
    }

    auto size = maximum < kQueueSize ? maximum : kQueueSize;
    if (!device.queue.create(size, base, description.getDmaAddress(), kBufferOffset)) {
      desktop::base::logError("%s's queue does not fit in the memory it was given.",
                              device.name.c_str());
      return false;
    }

    device.buffer = base + kBufferOffset;
    device.bufferAddress = description.getDmaAddress() + kBufferOffset;
    device.bufferSize = extent - kBufferOffset;

    device.transport->startQueue(0, size, device.queue.layout().descriptors,
                                 device.queue.layout().driverRing,
                                 device.queue.layout().deviceRing);
    device.transport->finish();
    return true;
  }

  desktop::base::Executor &executor_;
  std::vector<std::unique_ptr<BoundDevice>> devices_;
  std::vector<std::unique_ptr<DeviceServer>> servers_;
};

// What the Loader says to this process when the Device Manager opened the name it declared.
class ProviderImplementation : public desktop::rpc::Provider::Service {
public:
  ProviderImplementation(desktop::base::Executor &executor, VirtioEntropy &driver)
      : executor_(executor), driver_(driver) {}

  desktop::base::rpc::Handled connect(ConnectContext context) override {
    auto server = std::make_unique<desktop::rpc::DriverProvider::Server>(
        executor_, context.paramHandles.client, driver_);
    server->start();
    callers_.push_back(std::move(server));

    context.reply();
    co_return;
  }

private:
  desktop::base::Executor &executor_;
  VirtioEntropy &driver_;
  std::vector<std::unique_ptr<desktop::rpc::DriverProvider::Server>> callers_;
};

int main(int, char *argv[], char *[]) {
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

  VirtioEntropy driver(executor);
  ProviderImplementation answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, provider, answering);
  server.start();

  executor.run();

  desktop::base::logError("The loop ended, which it should not have.");
  return 1;
}

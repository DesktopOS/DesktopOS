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
#include <base/waiters.h>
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

// The queue size requested, well below any device's maximum. One request is outstanding at a time,
// so the ring holds no backlog.
constexpr uint16_t kQueueSize = 8;

// Where the rings end and the data buffer begins in the pool. A page, far more than
// eight-descriptor rings need, and it keeps the two off a shared cache line.
constexpr size_t kBufferOffset = kPageSize;

// The maximum returned by one read. A caller wanting more asks again; a device with less returns
// less.
constexpr uint32_t kMaxRead = 1024;

// One device this driver took.
struct BoundDevice {
  std::string name;

  // One of the two transports, used through the common interface. The bus is decided here and
  // nowhere else; everything below works the same either way.
  desktop::virtio::Transport *transport = nullptr;
  desktop::virtio::MmioTransport mmio;
  desktop::virtio::PciTransport pci;
  desktop::virtio::Queue queue;

  // The mapped windows a PCI function's capabilities named. Empty for an MMIO device, whose one
  // window is the one bind carried.
  std::vector<desktop::base::Pageset> regions;
  std::vector<desktop::base::Vmar> regionMappings;
  volatile uint8_t *bars[6] = {};

  // The interrupt programming the device needs, and whether its bus uses message-signaled
  // interrupts. Stored rather than applied on arrival, since a device reset clears the MSI-X
  // capability, so programming must follow the reset.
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

  // Set while a request is queued. The device fills whatever buffer it is given and callers have no
  // ordering requirements, so serializing costs nothing and the ring never needs to match
  // completions to callers.
  bool busy = false;

  // Where the queue's rings are, for laying them out again after a suspend reset the device.
  uint8_t *pool = nullptr;
  uint64_t poolAddress = 0;

  // Set between suspend and resume. A read arriving meanwhile waits in `resumed`, and suspend waits
  // in `idle` for the one the device has. Created with the executor, at start.
  bool suspended = false;
  std::unique_ptr<desktop::base::Waiters> resumed;
  std::unique_ptr<desktop::base::Waiters> idle;

  std::unique_ptr<desktop::rpc::DeviceProvider::Server> providerServer;
  std::vector<std::unique_ptr<desktop::rpc::Entropy::Server>> callers;
};

// Maps a register window so accesses reach the device rather than a cache.
//
// kStrongUncacheable is Device-nGnRnE on aarch64, as transport registers require: no gathering,
// reordering or early write acknowledgement. A write-back mapping would let the processor merge two
// register writes into a wider access the device does not implement, or hold a status read the
// driver is spinning on.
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

// Queues the buffer for `wanted` bytes and notifies the device. False if the queue is full or a
// request is already outstanding.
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

// Handles one interrupt: acknowledges the device, then takes a completion if present. True when the
// request finished, with `filled` set to how much of the buffer the device wrote, at most `wanted`.
//
// The device first, then the kernel. The device keeps asserting the line until its interrupt status
// is acknowledged, so acknowledging the kernel object first would unmask a still-asserted line and
// immediately re-enter here.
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
  device.idle->notify();
  return true;
}

// Takes the device from reset to running: at bind, and again on waking from suspend, which reset
// it. The queue is laid out afresh, which also empties it; nothing is outstanding when this runs.
bool configure(BoundDevice &device) {
  device.transport->begin();

  // After the reset, not before. A device reset clears the MSI-X capability (the enable bit and
  // every table entry), so a function programmed before begin() would silently fall back to
  // asserting an unrouted pin.
  if (device.onPci) {
    const char *reason = nullptr;
    if (!device.pci.useMessageInterrupt(device.bars, device.messageAddress, device.messageData,
                                        reason)) {
      desktop::base::logError("Could not allocate an interrupt for %s: %s.", device.name.c_str(),
                              reason);
      return false;
    }
  }

  // Only the version bit. An entropy device defines no features of its own, so this only confirms
  // both sides speak virtio 1.
  uint64_t settled = 0;
  if (!device.transport->negotiate(0, settled)) {
    desktop::base::logError("Feature negotiation with %s failed.", device.name.c_str());
    return false;
  }

  auto maximum = device.transport->queueSizeMax(0);
  if (!maximum) {
    desktop::base::logError("%s has no request queue.", device.name.c_str());
    return false;
  }

  auto size = maximum < kQueueSize ? maximum : kQueueSize;
  if (!device.queue.create(size, device.pool, device.poolAddress, kBufferOffset)) {
    desktop::base::logError("%s's queue does not fit in its memory.", device.name.c_str());
    return false;
  }

  device.transport->startQueue(0, size, device.queue.layout().descriptors,
                               device.queue.layout().driverRing, device.queue.layout().deviceRing);
  device.transport->finish();
  return true;
}

// Bytes contributed to the kernel's generator when a device is bound. See kernel/random.md.
constexpr uint32_t kSeedBytes = 64;

// Reads kSeedBytes from the device and adds them to the kernel's generator, once. On a board with
// no other entropy source, this is what lets getentropy return.
desktop::base::Task seedKernel(desktop::base::Executor &executor, BoundDevice &device) {
  auto wanted = static_cast<uint32_t>(std::min<size_t>(kSeedBytes, device.bufferSize));
  if (!offer(device, wanted)) {
    desktop::base::logError("Could not request a seed from %s.", device.name.c_str());
    co_return;
  }

  uint32_t filled = 0;
  for (;;) {
    auto status = co_await desktop::base::Awaitable(executor, device.interrupt.handle());
    if (status != desktop::SystemCallError::kSuccess) {
      device.busy = false;
      desktop::base::logError("Waiting for %s's interrupt failed (%ld).", device.name.c_str(),
                              static_cast<long>(status));
      co_return;
    }

    if (collect(device, wanted, filled)) {
      break;
    }
  }

  auto added = desktop::base::randomAdd(desktop::base::systemHandle(), device.buffer, filled);
  if (added != desktop::SystemCallError::kSuccess) {
    desktop::base::logError("The kernel rejected %s's seed (%ld).", device.name.c_str(),
                            static_cast<long>(added));
  }
}
} // namespace

// The service a caller gets when it opens an entropy device.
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

    while (device_.suspended) {
      co_await *device_.resumed;
    }

    // One request at a time; a caller arriving during another is told to retry.
    if (!offer(device_, wanted)) {
      context.fail(desktop::SystemCallError::kNotReady);
      co_return;
    }

    // Waits for the device like any other wait: the interrupt is an object and this awaits it.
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

// The manager's side: one server per connecting caller.
class DeviceServer : public desktop::rpc::DeviceProvider::Service {
public:
  DeviceServer(desktop::base::Executor &executor, BoundDevice &device)
      : executor_(executor), device_(device), service_(executor, device) {}

  desktop::base::rpc::Handled connect(ConnectContext context) override {
    auto server = std::make_unique<desktop::rpc::Entropy::Server>(
        executor_, context.paramHandles.client.take(), service_);
    server->start();
    device_.callers.push_back(std::move(server));

    context.reply();
    co_return;
  }

  // Lets the outstanding read finish, then resets the device so it uses no memory while the
  // machine sleeps. Reads arriving meanwhile wait for resume.
  desktop::base::rpc::Handled suspend(SuspendContext context) override {
    device_.suspended = true;
    while (device_.busy) {
      co_await *device_.idle;
    }

    device_.transport->reset();
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled resume(ResumeContext context) override {
    auto configured = configure(device_);
    device_.suspended = false;
    device_.resumed->notify();
    if (!configured) {
      context.fail(desktop::SystemCallError::kUnexpected);
      co_return;
    }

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
    desktop::base::Channel transport = context.paramHandles.transport.take();

    // Claimed first, so every exit path closes them; a decline leaves nothing behind. The handles
    // arrived in this process's table with the message, and the interrupt line stays held until
    // closed.
    auto device = std::make_unique<BoundDevice>();
    device->name = name;
    device->registers = desktop::base::Pageset(desktop::base::PagesetRef(
        context.paramHandles.registers.release(),
        static_cast<size_t>(description.getRegisterOffset() + description.getRegisterSize())));
    device->interrupt = context.paramHandles.interrupt.take();
    device->dma = desktop::base::Pageset(desktop::base::PagesetRef(
        context.paramHandles.dma.release(), static_cast<size_t>(description.getDmaSize())));
    desktop::base::Channel told = context.paramHandles.manager.take();

    if (!device->registers.valid() || !device->dma.valid()) {
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }

    // Which bus the device is on, which decides how it is reached. An MMIO transport's registers
    // are in the window bind named; a PCI function's window is its configuration space, and
    // everything else must be read from there.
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
          // An empty transport is normal, not a fault. The virt board publishes 32 regardless of
          // what is attached, and which device occupies one can only be learned by mapping it and
          // reading the device ID register.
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

    // A PCI function's registers are wherever its capabilities say, not where bind pointed. Each is
    // requested by the number its capability gives, which is why the bus driver publishes a window
    // per base address register, including empty ones.
    if (onPci) {
      desktop::base::rpc::Client transport(executor_, std::move(told),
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
          desktop::base::logWarning("Declining %s: register %u is missing.", name.c_str(), bar);
          context.fail(desktop::SystemCallError::kNotFound);
          co_return;
        }

        try {
          auto offset = static_cast<size_t>(response.results().getOffset());
          auto extent = offset + static_cast<size_t>(response.results().getSize());
          auto rounded = (extent + kPageSize - 1) & ~(kPageSize - 1);

          device->regions.emplace_back(
              desktop::base::PagesetRef(response.handles.pages.release(), rounded));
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

      // For a PCI function, the interrupt is a message it sends rather than a wire it asserts. The
      // manager allocates the vector, since that requires authority; this programs the device with
      // it, since those are the device's own registers.
      auto request = manager.messageInterruptRequest();
      auto response = co_await request.send();
      if (!response.ok()) {
        desktop::base::logDebug("Declining %s: it has no interrupt (%ld).", name.c_str(),
                                static_cast<long>(response.status()));
        context.fail(desktop::SystemCallError::kNotFound);
        co_return;
      }

      device->interrupt = response.handles.interrupt.take();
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

    servers_.push_back(std::make_unique<DeviceServer>(executor_, *device));
    device->providerServer = std::make_unique<desktop::rpc::DeviceProvider::Server>(
        executor_, std::move(pair.first), *servers_.back());
    device->providerServer->start();

    desktop::base::logInfo("Took %s: virtio device %u from vendor %x, interrupt %u.", name.c_str(),
                           device->transport->deviceId(), device->transport->vendorId(),
                           description.getInterruptNumber());

    executor_.spawn(seedKernel(executor_, *device));

    context.handles.provider = std::move(pair.second);
    devices_.push_back(std::move(device));
    context.reply();
    co_return;
  }

private:
  // Maps the pool, which holds the queue and the buffer the device fills, then takes the device
  // from reset to ready.
  bool start(BoundDevice &device, ::Device::Reader description) {
    auto extent = static_cast<size_t>(description.getDmaSize());

    device.dmaMapping = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, extent);
    device.pool = reinterpret_cast<uint8_t *>(
        device.dmaMapping.map(device.dma, extent, desktop::MemoryPermissions::kReadWrite,
                              desktop::MemoryCache::kWriteBack, 0, device.dmaMapping.start()));
    device.poolAddress = description.getDmaAddress();
    device.buffer = device.pool + kBufferOffset;
    device.bufferAddress = device.poolAddress + kBufferOffset;
    device.bufferSize = extent - kBufferOffset;
    device.resumed = std::make_unique<desktop::base::Waiters>(executor_);
    device.idle = std::make_unique<desktop::base::Waiters>(executor_);
    return configure(device);
  }

  desktop::base::Executor &executor_;
  std::vector<std::unique_ptr<BoundDevice>> devices_;
  std::vector<std::unique_ptr<DeviceServer>> servers_;
};

// Called by the Loader when the Device Manager opens the name this process declares.
class ProviderImplementation : public desktop::rpc::Provider::Service {
public:
  ProviderImplementation(desktop::base::Executor &executor, VirtioEntropy &driver)
      : executor_(executor), driver_(driver) {}

  desktop::base::rpc::Handled connect(ConnectContext context) override {
    auto server = std::make_unique<desktop::rpc::DriverProvider::Server>(
        executor_, context.paramHandles.client.take(), driver_);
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
    desktop::base::logWarning("Not started as a service.");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("Could not create an executor.");
    return 1;
  }

  VirtioEntropy driver(executor);
  ProviderImplementation answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
  server.start();

  executor.run();

  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Virtio block driver
 *   Desktop Drivers
 **********************************************************/
#include "../virtio/pci.h"
#include "../virtio/queue.h"
#include "../virtio/transport.h"

#include <base/channel.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/interrupt.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/vmar.h>
#include <block.capnp.h>
#include <block.rpc.h>
#include <device.capnp.h>
#include <device.rpc.h>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <utility>
#include <vector>

namespace {
constexpr size_t kPageSize = 0x1000;

// What virtio fixes for a block device whatever the medium is. A device whose medium has a
// different physical block size says so through a feature this does not negotiate; everything here
// is in these.
constexpr uint32_t kBlockSize = 512;

// The request the device reads before every transfer, and the byte it writes after one. Both are
// laid out by the specification and neither is this compiler's to arrange.
struct Request {
  uint32_t type;
  uint32_t reserved;
  uint64_t sector;
} __attribute__((packed));

static_assert(sizeof(Request) == 16);

constexpr uint32_t kRequestRead = 0;
constexpr uint32_t kRequestWrite = 1;
constexpr uint8_t kStatusOk = 0;

// The read-only feature. A device offering it will refuse writes, and a driver that did not notice
// would discover that one failed request at a time.
constexpr uint64_t kFeatureReadOnly = uint64_t{1} << 5;

// Where the capacity is in the device's configuration space, in 512-byte sectors.
constexpr size_t kConfigurationCapacity = 0;

constexpr uint16_t kQueueSize = 8;

// How the pool the Device Manager minted is divided. Eight descriptors is a hundred and
// twenty-eight bytes of table and two short rings, so the request header and the status byte share
// their page and everything from the second page on is payload.
//
// Nothing here may share a descriptor with anything else: the device is given three addresses and
// writes to two of them, so the status byte cannot sit inside the request it reports on.
constexpr size_t kRequestOffset = 0x800;
constexpr size_t kStatusOffset = 0x840;
constexpr size_t kPayloadOffset = kPageSize;

struct BoundDevice {
  std::string name;

  // One of the two, held by the interface the driver actually uses. Which bus a device is on is
  // settled where it is bound and nowhere else: everything below this line reads the same either
  // way.
  desktop::virtio::Transport *transport = nullptr;
  desktop::virtio::MmioTransport mmio;
  desktop::virtio::PciTransport pci;
  desktop::virtio::Queue queue;

  // The windows a PCI function's capabilities named, mapped. Empty for an MMIO device, which has
  // one window and it is the one bind carried.
  std::vector<desktop::base::Pageset> regions;
  std::vector<desktop::base::Vmar> regionMappings;
  volatile uint8_t *bars[6] = {};

  // What the device has to be programmed with to raise its interrupt. Kept rather than used where
  // it arrives: a device reset clears the MSI-X capability, so the programming comes after one.
  bool onPci = false;
  uint64_t messageAddress = 0;
  uint32_t messageData = 0;

  desktop::base::Pageset registers;
  desktop::base::Vmar registerMapping;
  desktop::base::Interrupt interrupt;
  desktop::base::Pageset dma;
  desktop::base::Vmar dmaMapping;

  uint8_t *pool = nullptr;
  uint64_t poolAddress = 0;
  uint8_t *payload = nullptr;
  uint64_t payloadAddress = 0;
  size_t payloadSize = 0;

  uint64_t capacity = 0;
  bool readOnly = false;

  desktop::base::Channel provider;
  std::unique_ptr<desktop::rpc::DeviceProvider::Server> providerServer;
  std::vector<std::unique_ptr<desktop::rpc::Block::Server>> callers;
};

// A register window, mapped so that reads and writes reach the device rather than a cache.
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

// The caller's buffer, mapped for as long as one transfer takes.
//
// The device cannot be pointed at it. A device reads and writes by physical address and there is no
// IOMMU on either architecture, and an ordinary pageset is pages gathered one at a time from
// wherever the allocator had one -- neither contiguous nor knowable from here. So a transfer goes
// through the pool the Device Manager minted, and this is the other end of that copy.
class Window {
public:
  Window(desktop::PagesetHandle handle, size_t extent, bool writable) {
    auto rounded = (extent + kPageSize - 1) & ~(kPageSize - 1);
    desktop::base::PagesetRef pageset(handle, rounded);

    vmar_ = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, rounded);
    base_ = reinterpret_cast<uint8_t *>(vmar_.map(
        pageset, rounded,
        writable ? desktop::MemoryPermissions::kReadWrite : desktop::MemoryPermissions::kRead,
        desktop::MemoryCache::kWriteBack, 0, vmar_.start()));
  }

  uint8_t *base() const { return base_; }

private:
  desktop::base::Vmar vmar_;
  uint8_t *base_ = nullptr;
};
} // namespace

// What a caller gets when it opens a block device.
class BlockService : public desktop::rpc::Block::Service {
public:
  BlockService(desktop::base::Executor &executor, BoundDevice &device)
      : executor_(executor), device_(device) {}

  desktop::base::rpc::Handled info(InfoContext context) override {
    context.results().setBlockSize(kBlockSize);
    context.results().setBlockCount(device_.capacity);
    context.results().setReadOnly(device_.readOnly);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled read(ReadContext context) override {
    return transfer(std::move(context), false);
  }

  desktop::base::rpc::Handled write(WriteContext context) override {
    return transfer(std::move(context), true);
  }

private:
  // One transfer, in whichever direction.
  //
  // The two are one request with one field different and the copy going the other way, so they are
  // one function. Written twice they would be two places for the bounds arithmetic to be wrong in,
  // and a test that reads would exercise only one of them.
  template <typename Context> desktop::base::rpc::Handled transfer(Context context, bool writing) {
    auto block = context.params().getBlock();
    auto count = context.params().getCount();
    auto offset = context.params().getOffset();
    auto buffer = context.paramHandles.buffer;

    // Closed however this ends. The handle moved into this process when the message arrived and
    // nothing else will give it back.
    desktop::base::Pageset owned(desktop::base::PagesetRef(buffer, 0));

    if (!count || !buffer.isValid()) {
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }

    if (writing && device_.readOnly) {
      context.fail(desktop::SystemCallError::kAccess);
      co_return;
    }

    if ((block >= device_.capacity) || (count > device_.capacity - block)) {
      context.fail(desktop::SystemCallError::kOutOfBounds);
      co_return;
    }

    // As much as fits in the pool, which is what bounds one request. A caller that wants more asks
    // again and is told how much moved, so it knows where to ask from.
    auto most = static_cast<uint32_t>(device_.payloadSize / kBlockSize);
    if (count > most) {
      count = most;
    }

    // One request at a time, for the reason the entropy driver serialises: the ring would carry
    // several, but nothing needs it yet and one outstanding request is one less thing to be wrong
    // about which completion belongs to whom.
    if (busy_) {
      context.fail(desktop::SystemCallError::kNotReady);
      co_return;
    }

    auto length = static_cast<size_t>(count) * kBlockSize;
    busy_ = true;

    try {
      Window window(buffer, static_cast<size_t>(offset) + length, !writing);

      if (writing) {
        memcpy(device_.payload, window.base() + offset, length);
      }

      auto request = reinterpret_cast<Request *>(device_.pool + kRequestOffset);
      request->type = writing ? kRequestWrite : kRequestRead;
      request->reserved = 0;
      request->sector = block;

      // Something the device would never write, so that a status the device did not touch does not
      // read as success.
      device_.pool[kStatusOffset] = 0xff;

      // Three descriptors, which is what makes a block request a chain: the device reads the
      // header, reads or writes the payload, and writes the status byte.
      desktop::virtio::Queue::Buffer buffers[] = {
          {device_.poolAddress + kRequestOffset, sizeof(Request), false},
          {device_.payloadAddress, static_cast<uint32_t>(length), !writing},
          {device_.poolAddress + kStatusOffset, 1, true},
      };

      uint16_t head = 0;
      if (!device_.queue.offer(buffers, 3, head)) {
        busy_ = false;
        context.fail(desktop::SystemCallError::kNotReady);
        co_return;
      }

      device_.transport->notify(0);

      for (;;) {
        auto status = co_await desktop::base::Awaitable(executor_, device_.interrupt.handle());
        if (status != desktop::SystemCallError::kSuccess) {
          busy_ = false;
          context.fail(status);
          co_return;
        }

        // The device first and the kernel second. The device goes on asserting the line until its
        // interrupt status is acknowledged, so acknowledging the object first would unmask a line
        // that is still raised and arrive straight back here.
        auto raised = device_.transport->interruptStatus();
        if (raised) {
          device_.transport->acknowledgeInterrupt(raised);
        }

        device_.interrupt.acknowledge();

        uint16_t completed = 0;
        uint32_t written = 0;
        if (device_.queue.take(completed, written)) {
          break;
        }
      }

      auto status = device_.pool[kStatusOffset];
      if (status != kStatusOk) {
        printf("%s failed a transfer at block %llu with status %u.\n", device_.name.c_str(),
               static_cast<unsigned long long>(block), status);
        busy_ = false;
        context.fail(desktop::SystemCallError::kUnexpected);
        co_return;
      }

      if (!writing) {
        memcpy(window.base() + offset, device_.payload, length);
      }
    } catch (const std::exception &thrown) {
      printf("%s could not reach the caller's buffer: %s.\n", device_.name.c_str(), thrown.what());
      busy_ = false;
      context.fail(desktop::SystemCallError::kAccess);
      co_return;
    }

    busy_ = false;
    context.results().setTransferred(count);
    context.reply();
    co_return;
  }

  desktop::base::Executor &executor_;
  BoundDevice &device_;
  bool busy_ = false;
};

// The manager's end: one connect per caller, each getting a server of its own.
class DeviceServer : public desktop::rpc::DeviceProvider::Service {
public:
  DeviceServer(desktop::base::Executor &executor, BoundDevice &device)
      : executor_(executor), device_(device), service_(executor, device) {}

  desktop::base::rpc::Handled connect(ConnectContext context) override {
    auto server = std::make_unique<desktop::rpc::Block::Server>(
        executor_, context.paramHandles.client, service_);
    server->start();
    device_.callers.push_back(std::move(server));

    context.reply();
    co_return;
  }

private:
  desktop::base::Executor &executor_;
  BoundDevice &device_;
  BlockService service_;
};

class VirtioBlock : public desktop::rpc::DriverProvider::Service {
public:
  explicit VirtioBlock(desktop::base::Executor &executor) : executor_(executor) {}

  desktop::base::rpc::Handled bind(BindContext context) override {
    auto description = context.params().getDevice();
    std::string name = description.getName().cStr();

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
            printf("VirtioBlock declines %s: %s.\n", name.c_str(), reason);
          }

          context.fail(desktop::SystemCallError::kNotFound);
          co_return;
        }

        device->transport = &device->mmio;
      } else if (!device->pci.probe(registers, reason)) {
        if (reason) {
          printf("VirtioBlock declines %s: %s.\n", name.c_str(), reason);
        }

        context.fail(desktop::SystemCallError::kNotFound);
        co_return;
      }
    } catch (const std::exception &thrown) {
      printf("VirtioBlock could not map %s: %s.\n", name.c_str(), thrown.what());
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
          printf("VirtioBlock declines %s: register %u is not there.\n", name.c_str(), bar);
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
          printf("VirtioBlock could not map %s's register %u: %s.\n", name.c_str(), bar,
                 thrown.what());
          context.fail(desktop::SystemCallError::kNotFound);
          co_return;
        }
      }

      if (!device->pci.attach(device->bars, reason)) {
        printf("VirtioBlock declines %s: %s.\n", name.c_str(), reason);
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
        printf("VirtioBlock declines %s: it has no interrupt (%ld).\n", name.c_str(),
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

    if (device->transport->deviceId() != desktop::virtio::Transport::kDeviceBlock) {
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
      printf("VirtioBlock could not start %s: %s.\n", name.c_str(), thrown.what());
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }

    auto pair = desktop::base::Channel::create();
    device->provider = std::move(pair.first);

    servers_.push_back(std::make_unique<DeviceServer>(executor_, *device));
    device->providerServer = std::make_unique<desktop::rpc::DeviceProvider::Server>(
        executor_, device->provider.handle(), *servers_.back());
    device->providerServer->start();

    printf("VirtioBlock took %s: %llu blocks of %u bytes%s, interrupt %u.\n", name.c_str(),
           static_cast<unsigned long long>(device->capacity), kBlockSize,
           device->readOnly ? ", read only" : "", description.getInterruptNumber());

    context.handles.provider = pair.second.release();
    devices_.push_back(std::move(device));
    context.reply();
    co_return;
  }

private:
  bool start(BoundDevice &device, ::Device::Reader description) {
    auto extent = static_cast<size_t>(description.getDmaSize());
    if (extent <= kPayloadOffset) {
      printf("%s was given too little memory to transfer through.\n", device.name.c_str());
      return false;
    }

    device.dmaMapping = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, extent);
    device.pool = reinterpret_cast<uint8_t *>(
        device.dmaMapping.map(device.dma, extent, desktop::MemoryPermissions::kReadWrite,
                              desktop::MemoryCache::kWriteBack, 0, device.dmaMapping.start()));
    device.poolAddress = description.getDmaAddress();

    device.transport->begin();

    // After the reset and not before it. A device reset clears the MSI-X capability -- the enable
    // bit and every table entry with it -- so a function programmed before begin() is one that
    // quietly falls back to asserting a pin, which on this machine is a wire nothing routes.
    if (device.onPci) {
      const char *reason = nullptr;
      if (!device.pci.useMessageInterrupt(device.bars, device.messageAddress, device.messageData,
                                          reason)) {
        printf("%s could not be given an interrupt: %s.\n", device.name.c_str(), reason);
        return false;
      }
    }

    uint64_t settled = 0;
    if (!device.transport->negotiate(kFeatureReadOnly, settled)) {
      printf("VirtioBlock and %s could not agree on features.\n", device.name.c_str());
      return false;
    }

    device.readOnly = (settled & kFeatureReadOnly) != 0;

    // The capacity is in the device's own configuration space rather than in any register the
    // transport defines, and it is in 512-byte sectors whatever the device calls a block.
    uint64_t capacity = device.transport->readConfiguration(kConfigurationCapacity);
    capacity |= uint64_t{device.transport->readConfiguration(kConfigurationCapacity + 4)} << 32;
    device.capacity = capacity;

    if (!capacity) {
      printf("%s has no capacity.\n", device.name.c_str());
      return false;
    }

    auto maximum = device.transport->queueSizeMax(0);
    if (!maximum) {
      printf("%s has no request queue.\n", device.name.c_str());
      return false;
    }

    auto size = maximum < kQueueSize ? maximum : kQueueSize;
    if (!device.queue.create(size, device.pool, device.poolAddress, kRequestOffset)) {
      printf("%s's queue does not fit in the memory it was given.\n", device.name.c_str());
      return false;
    }

    device.payload = device.pool + kPayloadOffset;
    device.payloadAddress = device.poolAddress + kPayloadOffset;
    device.payloadSize = extent - kPayloadOffset;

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
  ProviderImplementation(desktop::base::Executor &executor, VirtioBlock &driver)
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
  VirtioBlock &driver_;
  std::vector<std::unique_ptr<desktop::rpc::DriverProvider::Server>> callers_;
};

int main(int, char *argv[], char *[]) {
  printf("%s is running.\n", argv[0]);

  auto provider = desktop::base::providerChannel();
  if (!provider.isValid()) {
    printf("%s was not started as a service and has nothing to answer.\n", argv[0]);
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    printf("%s has no port to run on.\n", argv[0]);
    return 1;
  }

  VirtioBlock driver(executor);
  ProviderImplementation answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, provider, answering);
  server.start();

  executor.run();

  printf("%s's loop ended, which it should not have.\n", argv[0]);
  return 1;
}

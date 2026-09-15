/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   xHCI USB host controller
 *   Desktop Drivers
 **********************************************************/
#include "ring.h"
#include <pci/pci.h>

#include <algorithm>
#include <atomic>
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/interrupt.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/timer.h>
#include <base/vmar.h>
#include <cstdint>
#include <cstring>
#include <device.capnp.h>
#include <device.rpc.h>
#include <limits>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <usb.capnp.h>
#include <usb.rpc.h>
#include <vector>

namespace desktop::xhci {
namespace {
constexpr size_t kDmaPoolSize = 4 * 1024 * 1024;
constexpr size_t kBounceSize = kBoundary;
constexpr unsigned kMaximumSlots = 32;

// HCCPARAMS1, and the two bits of it this driver reads: whether the controller addresses
// sixty-four bits, and whether a context is 64 bytes rather than 32.
constexpr size_t kCapabilityParameters1 = 0x10;
constexpr uint32_t kCapability64Bit = 1u << 0;
constexpr uint32_t kCapabilityLargeContext = 1u << 2;

size_t alignUp(size_t value, size_t alignment) {
  return (value + alignment - 1) & ~(alignment - 1);
}

void relax() {
#ifdef __x86_64__
  asm volatile("pause");
#else
  asm volatile("yield");
#endif
}

uint8_t read8(const volatile uint8_t *base, size_t offset) { return base[offset]; }

uint32_t read32(const volatile uint8_t *base, size_t offset) {
  return *reinterpret_cast<const volatile uint32_t *>(base + offset);
}

void write32(volatile uint8_t *base, size_t offset, uint32_t value) {
  *reinterpret_cast<volatile uint32_t *>(base + offset) = value;
}

void write64(volatile uint8_t *base, size_t offset, uint64_t value) {
  write32(base, offset, static_cast<uint32_t>(value));
  write32(base, offset + 4, static_cast<uint32_t>(value >> 32));
}

constexpr unsigned kTransferIsochronous = 1;
constexpr unsigned kTransferBulk = 2;
constexpr unsigned kTransferInterrupt = 3;

struct Endpoint {
  uint8_t address = 0;
  uint8_t attributes = 0;
  uint16_t maxPacket = 0;
  uint8_t interval = 0;
  uint8_t maxBurst = 0;
  uint8_t mult = 0;
  uint16_t bytesPerInterval = 0;
  unsigned dci = 0;
  ProducerRing ring;
  Completion completion;

  // An interrupt IN transfer is the one kind that legitimately stays pending for as long as the
  // device has nothing to say -- minutes, at a keyboard nobody is typing at. So it cannot borrow
  // the device's single bounce buffer and transfer lock, which would hold every other transfer to
  // the same device for that whole time: a composite keyboard-and-mouse has an interrupt endpoint
  // per interface, and either one waiting would stop the other dead. These are the endpoint's own,
  // allocated for interrupt endpoints and empty for the rest, which use the device's.
  DmaPool::Allocation bounce;
  std::unique_ptr<base::AsyncMutex> lock;

  unsigned transferType() const { return attributes & 3; }
  bool pollsIndefinitely() const { return transferType() == kTransferInterrupt; }
};

struct Interface {
  uint8_t number = 0;
  uint8_t alternate = 0;
  uint8_t classCode = 0;
  uint8_t subclass = 0;
  uint8_t protocol = 0;
  std::vector<uint8_t> endpoints;
  uint64_t publication = 0;
  size_t transport = std::numeric_limits<size_t>::max();
};

struct Device {
  explicit Device(base::Executor &executor) : transferLock(executor) {}

  unsigned slot = 0;
  unsigned rootPort = 0;
  Device *parent = nullptr;
  unsigned parentPort = 0;
  unsigned tier = 0;
  uint32_t route = 0;
  unsigned speed = 0;
  uint8_t address = 0;
  uint16_t vendor = 0;
  uint16_t product = 0;
  uint16_t release = 0;
  uint8_t deviceClass = 0;
  uint8_t deviceSubclass = 0;
  uint8_t deviceProtocol = 0;
  uint8_t configuration = 0;
  bool connected = true;
  bool hub = false;
  bool hubSuperSpeed = false;
  bool hubMultiTt = false;
  unsigned hubPorts = 0;
  unsigned hubTtThink = 0;
  unsigned ttHubSlot = 0;
  unsigned ttPort = 0;

  DmaPool::Allocation deviceContext;
  DmaPool::Allocation inputContext;
  DmaPool::Allocation bounce;
  Endpoint control;
  std::vector<Endpoint> endpoints;
  std::vector<Interface> interfaces;
  base::AsyncMutex transferLock;
};

struct CommandResult {
  bool ok = false;
  unsigned code = 0;
  unsigned slot = 0;
};

struct TransferResult {
  bool ok = false;
  bool stalled = false;
  bool timedOut = false;
  bool canceled = false;
  unsigned transferred = 0;
};

struct SetupPacket {
  uint8_t requestType;
  uint8_t request;
  uint16_t value;
  uint16_t index;
  uint16_t length;
} __attribute__((packed));
static_assert(sizeof(SetupPacket) == 8);

constexpr uint8_t kRequestGetDescriptor = 6;
constexpr uint8_t kRequestSetConfiguration = 9;
constexpr uint8_t kRequestClearFeature = 1;
constexpr uint8_t kRequestSetFeature = 3;
constexpr uint8_t kRequestSetHubDepth = 12;
constexpr uint16_t kFeatureEndpointHalt = 0;
constexpr uint8_t kDescriptorDevice = 1;
constexpr uint8_t kDescriptorConfiguration = 2;
constexpr uint8_t kDescriptorInterface = 4;
constexpr uint8_t kDescriptorEndpoint = 5;
constexpr uint8_t kDescriptorSsCompanion = 48;
constexpr uint8_t kDescriptorHub = 0x29;
constexpr uint8_t kDescriptorSuperSpeedHub = 0x2a;
constexpr uint16_t kFeaturePortPower = 8;
constexpr uint16_t kFeaturePortReset = 4;
constexpr uint16_t kFeaturePortConnectionChange = 16;
constexpr uint32_t kHubPortConnected = 1 << 0;
constexpr uint32_t kHubPortEnabled = 1 << 1;
constexpr uint32_t kHubPortLowSpeed = 1 << 9;
constexpr uint32_t kHubPortHighSpeed = 1 << 10;
} // namespace

class Controller;

class UsbService : public rpc::UsbDevice::Service {
public:
  UsbService(Controller &controller, Device &device, Interface &interface)
      : controller_(controller), device_(device), interface_(interface) {}

  base::rpc::Handled info(InfoContext context) override;
  base::rpc::Handled control(ControlContext context) override;
  base::rpc::Handled transfer(TransferContext context) override;
  base::rpc::Handled clearHalt(ClearHaltContext context) override;

private:
  Controller &controller_;
  Device &device_;
  Interface &interface_;
};

class BusCallers : public rpc::DeviceProvider::Service {
public:
  base::rpc::Handled connect(ConnectContext context) override {
    held_.emplace_back(base::ChannelRef(context.paramHandles.client));
    context.reply();
    co_return;
  }

  base::rpc::Handled detach(DetachContext context) override {
    held_.clear();
    context.reply();
    co_return;
  }

private:
  std::vector<base::Channel> held_;
};

class Controller : public rpc::DriverProvider::Service {
public:
  explicit Controller(base::Executor &executor) : executor_(executor), commandLock_(executor) {}

  base::rpc::Handled bind(BindContext context) override {
    if (controller_) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto description = context.params().getDevice();
    name_ = description.getName().cStr();
    node_ = description.getNode();
    registers_ = base::Pageset(base::PagesetRef(
        context.paramHandles.registers,
        static_cast<size_t>(description.getRegisterOffset() + description.getRegisterSize())));
    interrupt_ = base::Interrupt(base::InterruptRef(context.paramHandles.interrupt));
    dma_ = base::Pageset(
        base::PagesetRef(context.paramHandles.dma, static_cast<size_t>(description.getDmaSize())));
    told_ = base::Channel(base::ChannelRef(context.paramHandles.manager));

    if (!registers_.valid() || !dma_.valid() || !told_.valid() ||
        (description.getDmaSize() != kDmaPoolSize)) {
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
      auto first = mapInitialRegisters(description);
      if (onPci) {
        pci_.probe(first);
        if (!co_await attachPci(reason)) {
          // An error, not a note. A driver offered a device it matched by class is the only one
          // that was going to drive it, so refusing is the end of that controller rather than one
          // candidate among several stepping aside -- and the log keeps info and above, so saying
          // this any quieter is saying nothing at all.
          base::logError("Declining %s: %s.", name_.c_str(), reason);
          context.fail(SystemCallError::kNotFound);
          co_return;
        }
      } else {
        controller_ = first;
        if (!interrupt_.valid()) {
          base::logError("Declining %s: the platform controller has no wired interrupt.",
                         name_.c_str());
          context.fail(SystemCallError::kNotFound);
          co_return;
        }
      }

      mapDma(description);
      if (!start(reason)) {
        base::logError("Could not start %s: %s.", name_.c_str(), reason);
        context.fail(SystemCallError::kNotFound);
        co_return;
      }
    } catch (const std::exception &thrown) {
      base::logError("Could not attach %s: %s.", name_.c_str(), thrown.what());
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    managerTransport_ = std::make_unique<base::rpc::Client>(executor_, told_.handle(),
                                                            rpc::DeviceManager::kInterfaceId);
    manager_ = std::make_unique<rpc::DeviceManager::Client>(*managerTransport_);
    managerTransport_->start();

    auto pair = base::Channel::create();
    provider_ = std::move(pair.first);
    providerServer_ =
        std::make_unique<rpc::DeviceProvider::Server>(executor_, provider_.handle(), busCallers_);
    providerServer_->start();
    context.handles.provider = pair.second.release();

    base::logInfo("Took %s: xHCI %x, %u ports, %u slots, %s addressing%s.", name_.c_str(), version_,
                  ports_, slots_, wide_ ? "64-bit" : "32-bit",
                  contextSize_ == 64 ? ", 64-byte contexts" : "");
    context.reply();
    executor_.spawn(pump());
    executor_.spawn(initialScan());
    co_return;
  }

  base::Async<TransferResult> controlTransfer(Device &device, const SetupPacket &setup,
                                              void *buffer) {
    auto held = co_await device.transferLock.lock();
    if (!device.connected || (setup.length > device.bounce.size)) {
      TransferResult result;
      result.canceled = !device.connected;
      co_return result;
    }

    auto input = (setup.requestType & 0x80) != 0;
    if (setup.length && !input) {
      memcpy(device.bounce.memory, buffer, setup.length);
    }

    uint64_t immediate = 0;
    memcpy(&immediate, &setup, sizeof(setup));
    auto transferType = setup.length ? (input ? 3u : 2u) : 0u;
    device.control.ring.enqueue(
        {immediate, 8, trbType(kTrbSetup) | kImmediateData | (transferType << 16)});

    if (setup.length) {
      device.control.ring.enqueue(
          {device.bounce.physical, setup.length,
           trbType(kTrbData) | kInterruptOnShort | (input ? kDirectionIn : 0)});
    }
    auto statusTrb =
        device.control.ring.enqueue({0, 0,
                                     trbType(kTrbStatus) | kInterruptOnCompletion |
                                         ((!setup.length || !input) ? kDirectionIn : 0)});

    prepareTransfer(device.control, statusTrb, setup.length);
    activeTransfers_[device.slot][device.control.dci] = &device.control;
    ringDoorbell(device.slot, device.control.dci);
    co_await CompletionAwaiter(device.control.completion);

    auto result = finishTransfer(device.control, setup.length);
    if (result.ok && setup.length && input) {
      memcpy(buffer, device.bounce.memory, result.transferred);
    }
    co_return result;
  }

  base::Async<TransferResult> endpointTransfer(Device &device, Endpoint &endpoint, void *buffer,
                                               size_t length) {
    auto &bounce = transferBuffer(device, endpoint);
    auto held = co_await (endpoint.lock ? *endpoint.lock : device.transferLock).lock();
    if (!device.connected || (length > bounce.size)) {
      TransferResult result;
      result.canceled = !device.connected;
      co_return result;
    }

    auto input = (endpoint.address & 0x80) != 0;
    if (length && !input) {
      memcpy(bounce.memory, buffer, length);
    }

    auto trb =
        endpoint.ring.enqueue({bounce.physical, static_cast<uint32_t>(length),
                               trbType(kTrbNormal) | kInterruptOnShort | kInterruptOnCompletion});
    prepareTransfer(endpoint, trb, static_cast<unsigned>(length));
    activeTransfers_[device.slot][endpoint.dci] = &endpoint;
    base::logDebug("%s USB transfer: slot %u, endpoint %02x, %zu bytes, TRB %llx.", name_.c_str(),
                   device.slot, endpoint.address, length, static_cast<unsigned long long>(trb));
    ringDoorbell(device.slot, endpoint.dci);
    co_await CompletionAwaiter(endpoint.completion);

    auto result = finishTransfer(endpoint, length);
    base::logDebug("%s USB completion: slot %u, endpoint %02x, code %u, %u bytes, timeout %u.",
                   name_.c_str(), device.slot, endpoint.address, endpoint.completion.code,
                   result.transferred, result.timedOut ? 1u : 0u);
    if (result.ok && length && input) {
      memcpy(buffer, bounce.memory, result.transferred);
    }
    co_return result;
  }

  // What an endpoint copies through, which is its own only where it has one. See Endpoint::bounce.
  static DmaPool::Allocation &transferBuffer(Device &device, Endpoint &endpoint) {
    return endpoint.bounce.memory ? endpoint.bounce : device.bounce;
  }

  base::Async<bool> clearEndpointHalt(Device &device, Endpoint &endpoint) {
    SetupPacket setup{0x02, kRequestClearFeature, kFeatureEndpointHalt, endpoint.address, 0};
    auto cleared = co_await controlTransfer(device, setup, nullptr);
    if (!cleared.ok) {
      co_return false;
    }

    auto reset = co_await command(
        {0, 0, trbType(kTrbResetEndpoint) | (endpoint.dci << 16) | (device.slot << 24)});
    if (!reset.ok) {
      co_return false;
    }
    endpoint.ring.reset();
    auto dequeue =
        co_await command({endpoint.ring.physical() | 1, 0,
                          trbType(kTrbSetDequeue) | (endpoint.dci << 16) | (device.slot << 24)});
    co_return dequeue.ok;
  }

  Endpoint *findEndpoint(Device &device, uint8_t address) {
    for (auto &endpoint : device.endpoints) {
      if (endpoint.address == address) {
        return &endpoint;
      }
    }
    return nullptr;
  }

private:
  static constexpr size_t kOperationalCommand = 0x00;
  static constexpr size_t kOperationalStatus = 0x04;
  static constexpr size_t kOperationalPageSize = 0x08;
  static constexpr size_t kOperationalCommandRing = 0x18;
  static constexpr size_t kOperationalDeviceContext = 0x30;
  static constexpr size_t kOperationalConfigure = 0x38;
  static constexpr size_t kOperationalPortBase = 0x400;
  static constexpr size_t kPortStride = 0x10;
  static constexpr uint32_t kCommandRun = 1 << 0;
  static constexpr uint32_t kCommandReset = 1 << 1;
  static constexpr uint32_t kCommandInterruptEnable = 1 << 2;
  static constexpr uint32_t kStatusHalted = 1 << 0;
  static constexpr uint32_t kStatusEventInterrupt = 1 << 3;
  static constexpr uint32_t kStatusNotReady = 1 << 11;
  static constexpr uint32_t kPortConnected = 1 << 0;
  static constexpr uint32_t kPortEnabled = 1 << 1;
  static constexpr uint32_t kPortReset = 1 << 4;
  static constexpr uint32_t kPortChangeBits = 0x00fe0000;
  static constexpr uint32_t kPortNeutral = 0x0e00c3e0;

  static constexpr size_t kInterrupterManagement = 0x00;
  static constexpr size_t kInterrupterModeration = 0x04;
  static constexpr size_t kEventRingSegmentCount = 0x08;
  static constexpr size_t kEventRingSegmentBase = 0x10;
  static constexpr size_t kEventRingDequeue = 0x18;
  static constexpr uint32_t kInterruptPending = 1 << 0;
  static constexpr uint64_t kEventHandlerBusy = 1 << 3;

  volatile uint8_t *mapInitialRegisters(::Device::Reader description) {
    auto extent =
        static_cast<size_t>(description.getRegisterOffset() + description.getRegisterSize());
    auto rounded = alignUp(extent, kPageSize);
    registerMapping_ = base::Vmar::reserve(kCurrentAddressSpace, rounded);
    auto mapped =
        registerMapping_.map(registers_, rounded, MemoryPermissions::kReadWrite,
                             MemoryCache::kStrongUncacheable, 0, registerMapping_.start());
    return reinterpret_cast<volatile uint8_t *>(mapped) + description.getRegisterOffset();
  }

  void mapDma(::Device::Reader description) {
    dmaMapping_ = base::Vmar::reserve(kCurrentAddressSpace, kDmaPoolSize);
    auto mapped = dmaMapping_.map(dma_, kDmaPoolSize, MemoryPermissions::kReadWrite,
                                  MemoryCache::kWriteBack, 0, dmaMapping_.start());
    poolAddress_ = description.getDmaAddress();
    pool_.attach(reinterpret_cast<uint8_t *>(mapped), poolAddress_, kDmaPoolSize);
  }

  base::Async<bool> attachPci(const char *&reason) {
    base::rpc::Client transport(executor_, told_.handle(), rpc::DeviceManager::kInterfaceId);
    rpc::DeviceManager::Client manager(transport);
    transport.start();

    auto needed = pci_.neededRegisters() | 1u;
    for (unsigned bar = 0; bar < 6; ++bar) {
      if (!(needed & (1u << bar))) {
        continue;
      }
      auto request = manager.regionRequest();
      request.setIndex(1 + bar);
      auto response = co_await request.send();
      if (!response.ok()) {
        reason = "a required PCI BAR was not assigned";
        transport.stop();
        co_return false;
      }

      auto offset = static_cast<size_t>(response.results().getOffset());
      auto extent = offset + static_cast<size_t>(response.results().getSize());
      auto rounded = alignUp(extent, kPageSize);
      barPages_.emplace_back(base::PagesetRef(response.handles.pages, rounded));
      barMappings_.push_back(base::Vmar::reserve(kCurrentAddressSpace, rounded));
      auto mapped =
          barMappings_.back().map(barPages_.back(), rounded, MemoryPermissions::kReadWrite,
                                  MemoryCache::kStrongUncacheable, 0, barMappings_.back().start());
      bars_[bar] = reinterpret_cast<volatile uint8_t *>(mapped) + offset;
    }

    controller_ = bars_[0];
    if (!controller_) {
      reason = "BAR 0 containing xHCI registers is absent";
      transport.stop();
      co_return false;
    }

    auto request = manager.messageInterruptRequest();
    auto response = co_await request.send();
    if (!response.ok()) {
      reason = "the PCI function could not allocate a message interrupt";
      transport.stop();
      co_return false;
    }
    interrupt_ = base::Interrupt(base::InterruptRef(response.handles.interrupt));
    if (!pci_.programOneVector(bars_, response.results().getAddress(), response.results().getData(),
                               reason)) {
      transport.stop();
      co_return false;
    }
    transport.stop();
    co_return true;
  }

  bool wait32(const volatile uint8_t *base, size_t offset, uint32_t mask, uint32_t wanted) {
    for (unsigned attempt = 0; attempt < 10000000; ++attempt) {
      if ((read32(base, offset) & mask) == wanted) {
        return true;
      }
      relax();
    }
    return false;
  }

  bool takeOwnership(const char *&reason) {
    auto offset = static_cast<size_t>(read32(controller_, kCapabilityParameters1) >> 16) * 4;
    for (unsigned capabilities = 0; offset && capabilities < 256; ++capabilities) {
      auto header = read32(controller_, offset);
      if ((header & 0xff) == 1) {
        write32(controller_, offset, header | (1u << 24));
        if (!wait32(controller_, offset, 1u << 16, 0)) {
          reason = "firmware did not release xHCI ownership";
          return false;
        }

        constexpr uint32_t kSmiEnables = 0x0000e011;
        auto control = read32(controller_, offset + 4);
        write32(controller_, offset + 4, (control & ~kSmiEnables) & 0x0000ffff);
        return true;
      }
      auto next = (header >> 8) & 0xff;
      offset = next ? offset + next * 4 : 0;
    }
    return true;
  }

  bool start(const char *&reason) {
    version_ = read32(controller_, 0) >> 16;
    if (version_ < 0x0090) {
      reason = "the register window is not an xHCI controller";
      return false;
    }
    if (!takeOwnership(reason)) {
      return false;
    }

    operational_ = controller_ + read8(controller_, 0);
    auto parameters1 = read32(controller_, 4);
    auto parameters2 = read32(controller_, 8);
    ports_ = parameters1 >> 24;
    slots_ = std::min<unsigned>(parameters1 & 0xff, kMaximumSlots);
    scratchpads_ = (((parameters2 >> 27) & 0x1f) << 5) | ((parameters2 >> 21) & 0x1f);
    auto parameters = read32(controller_, kCapabilityParameters1);
    wide_ = (parameters & kCapability64Bit) != 0;
    contextSize_ = (parameters & kCapabilityLargeContext) ? 64 : 32;

    // Every pointer this driver programs -- the device context array, both rings, the scratchpad
    // array, each device context and every transfer buffer -- is written as sixty-four bits. A
    // controller without this capability latches the low thirty-two and the upper half must be
    // zero, so a pool above four gigabytes is memory it would silently DMA somewhere else.
    // Refusing is the only honest answer; see the same check in drivers/ahci.
    if (!wide_ && ((poolAddress_ + kDmaPoolSize) > 0x100000000ull)) {
      reason = "the controller addresses 32 bits and its memory is above four gigabytes";
      return false;
    }
    doorbells_ = controller_ + (read32(controller_, 0x14) & ~uint32_t{3});
    runtime_ = controller_ + (read32(controller_, 0x18) & ~uint32_t{0x1f});
    interrupter_ = runtime_ + 0x20;

    write32(operational_, kOperationalCommand,
            read32(operational_, kOperationalCommand) & ~kCommandRun);
    if (!wait32(operational_, kOperationalStatus, kStatusHalted, kStatusHalted)) {
      reason = "the controller would not halt";
      return false;
    }
    write32(operational_, kOperationalCommand,
            read32(operational_, kOperationalCommand) | kCommandReset);
    if (!wait32(operational_, kOperationalCommand, kCommandReset, 0) ||
        !wait32(operational_, kOperationalStatus, kStatusNotReady, 0)) {
      reason = "the controller would not reset";
      return false;
    }
    if (!(read32(operational_, kOperationalPageSize) & 1)) {
      reason = "the controller does not support 4 KiB pages";
      return false;
    }

    dcbaa_ = pool_.allocate(kPageSize, kPageSize, kBoundary);
    if (!dcbaa_.memory || !commandRing_.create(pool_) || !eventRing_.create(pool_)) {
      reason = "the controller's DMA pool cannot hold its rings";
      return false;
    }

    if (scratchpads_) {
      scratchpadArray_ =
          pool_.allocate(alignUp(scratchpads_ * sizeof(uint64_t), 64), 64, kBoundary);
      if (!scratchpadArray_.memory) {
        reason = "the controller's DMA pool cannot hold scratchpad pointers";
        return false;
      }
      auto pointers = reinterpret_cast<uint64_t *>(scratchpadArray_.memory);
      for (unsigned i = 0; i < scratchpads_; ++i) {
        auto page = pool_.allocate(kPageSize, kPageSize, kBoundary);
        if (!page.memory) {
          reason = "the controller's DMA pool cannot hold scratchpads";
          return false;
        }
        pointers[i] = page.physical;
      }
      reinterpret_cast<uint64_t *>(dcbaa_.memory)[0] = scratchpadArray_.physical;
    }

    erst_ = pool_.allocate(kPageSize, kPageSize, kBoundary);
    if (!erst_.memory) {
      reason = "the controller's DMA pool cannot hold its event table";
      return false;
    }
    auto eventTable = reinterpret_cast<uint64_t *>(erst_.memory);
    eventTable[0] = eventRing_.physical();
    eventTable[1] = EventRing::count();

    write64(operational_, kOperationalDeviceContext, dcbaa_.physical);
    write64(operational_, kOperationalCommandRing, commandRing_.physical() | 1);
    write32(operational_, kOperationalConfigure, slots_);
    write32(interrupter_, kInterrupterModeration, 0);
    write32(interrupter_, kEventRingSegmentCount, 1);
    write64(interrupter_, kEventRingSegmentBase, erst_.physical);
    write64(interrupter_, kEventRingDequeue, eventRing_.physical());
    write32(interrupter_, kInterrupterManagement, 1 << 1);

    write32(operational_, kOperationalCommand, kCommandRun | kCommandInterruptEnable);
    if (!wait32(operational_, kOperationalStatus, kStatusHalted, 0)) {
      reason = "the controller would not run";
      return false;
    }
    return true;
  }

  void ringDoorbell(unsigned slot, unsigned target) {
    std::atomic_thread_fence(std::memory_order_seq_cst);
    write32(doorbells_, slot * 4, target);
  }

  void prepareTransfer(Endpoint &endpoint, uint64_t expected, unsigned requested) {
    endpoint.completion = {};
    endpoint.completion.active = true;
    endpoint.completion.expected = expected;
    endpoint.completion.requested = requested;
    endpoint.completion.serial = ++completionSerial_;

    // Everything else is given five seconds, a device that answers no faster than that being a
    // device that has stopped answering. An interrupt endpoint gets none: waiting is what it is
    // for, and a deadline here would abandon a queued TRB that the controller still owns and will
    // still complete, leaving the ring with one more transfer on it than the driver believes.
    // Removal is what ends such a transfer, through cancelTransfers.
    if (!endpoint.pollsIndefinitely()) {
      executor_.spawn(timeout(endpoint.completion, endpoint.completion.serial));
    }
  }

  TransferResult finishTransfer(Endpoint &endpoint, size_t requested) {
    auto completion = endpoint.completion;
    endpoint.completion.active = false;
    TransferResult result;
    result.stalled = completion.code == kCompletionStall;
    result.timedOut = completion.timedOut;
    result.canceled = completion.canceled;
    result.ok = (completion.code == kCompletionSuccess) || (completion.code == kCompletionShort) ||
                completion.shortPacket;
    if (result.ok) {
      result.transferred =
          completion.shortPacket
              ? completion.shortLength
              : static_cast<unsigned>(requested - std::min<size_t>(requested, completion.residual));
    }
    return result;
  }

  base::Async<CommandResult> command(Trb trb) {
    auto held = co_await commandLock_.lock();
    commandCompletion_ = {};
    commandCompletion_.active = true;
    commandCompletion_.expected = commandRing_.enqueue(trb);
    commandCompletion_.serial = ++completionSerial_;
    executor_.spawn(timeout(commandCompletion_, commandCompletion_.serial));
    ringDoorbell(0, 0);
    co_await CompletionAwaiter(commandCompletion_);
    CommandResult result{commandCompletion_.code == kCompletionSuccess, commandCompletion_.code,
                         commandCompletion_.slot};
    commandCompletion_.active = false;
    co_return result;
  }

  base::Task timeout(Completion &completion, uint64_t serial) {
    auto timer = base::Timer::create();
    timer.set(kSystemCallTimerRelative, 5ull * 1000 * 1000);
    (void)co_await base::Awaitable(executor_, timer.handle());
    if (completion.active && !completion.done && (completion.serial == serial)) {
      base::logError("%s timed out waiting for TRB %llx (%u bytes): USBSTS %08x, IMAN %08x, "
                     "event dequeue %llx.",
                     name_.c_str(), static_cast<unsigned long long>(completion.expected),
                     completion.requested, read32(operational_, kOperationalStatus),
                     read32(interrupter_, kInterrupterManagement),
                     static_cast<unsigned long long>(eventRing_.dequeue()));
      completion.timedOut = true;
      complete(completion);
    }
  }

  void drainEvents() {
    Trb event;
    while (eventRing_.take(event)) {
      auto type = (event.control >> 10) & 0x3f;
      auto code = event.status >> 24;
      if (type == kTrbCommandCompletion) {
        auto pointer = event.parameter & ~uint64_t{0xf};
        if (commandCompletion_.active && (pointer == commandCompletion_.expected)) {
          commandCompletion_.code = code;
          commandCompletion_.slot = event.control >> 24;
          complete(commandCompletion_);
        }
      } else if (type == kTrbTransferEvent) {
        auto slot = event.control >> 24;
        auto dci = (event.control >> 16) & 0x1f;
        if ((slot <= kMaximumSlots) && (dci < 32)) {
          auto endpoint = activeTransfers_[slot][dci];
          if (endpoint && endpoint->completion.active) {
            auto pointer = event.parameter & ~uint64_t{0xf};
            auto residual = event.status & 0xffffff;
            if (code == kCompletionShort) {
              endpoint->completion.shortPacket = true;
              endpoint->completion.shortLength = endpoint->completion.requested -
                                                 std::min(endpoint->completion.requested, residual);
              endpoint->completion.residual = residual;
              if (pointer != endpoint->completion.expected) {
                continue;
              }
            }
            endpoint->completion.code = code;
            endpoint->completion.residual = residual;
            complete(endpoint->completion);
            activeTransfers_[slot][dci] = nullptr;
          }
        }
      } else if (type == kTrbPortStatus) {
        portChangePending_ = true;
      }
    }
  }

  base::Task pump() {
    for (;;) {
      auto status = co_await base::Awaitable(executor_, interrupt_);
      if (status != SystemCallError::kSuccess) {
        base::logError("%s interrupt wait failed: %u.", name_.c_str(),
                       static_cast<unsigned>(status));
        co_return;
      }

      // Clear USBSTS.EINT before IMAN.IP, while EHB still suppresses new interrupts.
      write32(operational_, kOperationalStatus, kStatusEventInterrupt);
      write32(interrupter_, kInterrupterManagement,
              read32(interrupter_, kInterrupterManagement) | kInterruptPending);
      (void)read32(interrupter_, kInterrupterManagement);

      for (;;) {
        drainEvents();

        // Ack discards accumulated kernel notifications, so it goes before the write that clears
        // the busy flag: after that write the controller may raise an interrupt this must not
        // throw away.
        interrupt_.acknowledge();
        write64(interrupter_, kEventRingDequeue, eventRing_.dequeue() | kEventHandlerBusy);
        (void)read32(interrupter_, kInterrupterManagement);

        // An event posted between the drain above and the write that cleared the busy flag is one
        // the controller raises no further interrupt for: it was suppressed while the flag was set,
        // and the acknowledge discarded any notification it did manage to send. Look again, and
        // leave only with the ring empty and the flag already clear, which is the state a new event
        // does interrupt. Without this the driver waits forever for a completion already in memory.
        if (!eventRing_.pending()) {
          break;
        }

        base::logDebug("%s took an event that arrived while the ring was being drained.",
                       name_.c_str());
      }

      if (initialScanComplete_ && portChangePending_ && !rootChangeRunning_) {
        rootChangeRunning_ = true;
        executor_.spawn(serviceRootChanges());
      }
    }
  }

  void complete(Completion &completion) {
    completion.done = true;
    if (completion.waiter) {
      executor_.ready(std::exchange(completion.waiter, {}));
    }
  }

  void cancelCompletion(Completion &completion) {
    if (completion.active && !completion.done) {
      completion.canceled = true;
      complete(completion);
    }
  }

  void cancelTransfers(Device &device) {
    cancelCompletion(device.control.completion);
    for (auto &endpoint : device.endpoints) {
      cancelCompletion(endpoint.completion);
    }
    for (unsigned dci = 0; dci < 32; ++dci) {
      activeTransfers_[device.slot][dci] = nullptr;
    }
  }

  base::Async<bool> removeDevice(Device &device) {
    if (!device.connected) {
      co_return true;
    }
    device.connected = false;
    cancelTransfers(device);
    base::logInfo("%s disconnected USB %04x:%04x on root port %u, slot %u.", name_.c_str(),
                  device.vendor, device.product, device.rootPort, device.slot);

    for (auto &candidate : devices_) {
      if (candidate->connected && (candidate->parent == &device)) {
        (void)co_await removeDevice(*candidate);
      }
    }

    for (auto &interface : device.interfaces) {
      if (interface.publication) {
        auto request = manager_->removeRequest();
        request.setDeviceId(interface.publication);
        (void)co_await request.send();
        interface.publication = 0;
      }
      if (interface.transport < interfaceChannels_.size()) {
        interfaceChannels_[interface.transport] = {};
      }
    }

    auto disabled = co_await command({0, 0, trbType(kTrbDisableSlot) | (device.slot << 24)});
    reinterpret_cast<uint64_t *>(dcbaa_.memory)[device.slot] = 0;
    device.control.ring.release(pool_);
    for (auto &endpoint : device.endpoints) {
      endpoint.ring.release(pool_);
      pool_.release(endpoint.bounce);
      endpoint.bounce = {};
    }
    pool_.release(device.bounce);
    pool_.release(device.inputContext);
    pool_.release(device.deviceContext);
    device.bounce = {};
    device.inputContext = {};
    device.deviceContext = {};
    co_return disabled.ok;
  }

  base::Async<bool> delay(uint64_t microseconds) {
    auto timer = base::Timer::create();
    timer.set(kSystemCallTimerRelative, microseconds);
    (void)co_await base::Awaitable(executor_, timer.handle());
    co_return true;
  }

  uint32_t port(unsigned number) const {
    return read32(operational_, kOperationalPortBase + (number - 1) * kPortStride);
  }

  void writePort(unsigned number, uint32_t value) {
    write32(operational_, kOperationalPortBase + (number - 1) * kPortStride, value);
  }

  bool resetPort(unsigned number) {
    auto status = port(number);
    if (!(status & kPortConnected)) {
      return false;
    }
    writePort(number, (status & kPortNeutral) | kPortReset | (status & kPortChangeBits));
    for (unsigned attempt = 0; attempt < 10000000; ++attempt) {
      status = port(number);
      if (!(status & kPortConnected)) {
        return false;
      }
      if (!(status & kPortReset) && (status & kPortEnabled)) {
        writePort(number, (status & kPortNeutral) | (status & kPortChangeBits));
        return true;
      }
      relax();
    }
    return false;
  }

  uint32_t *inputContext(Device &device, unsigned index) {
    return reinterpret_cast<uint32_t *>(device.inputContext.memory + index * contextSize_);
  }

  uint32_t *deviceContext(Device &device, unsigned index) {
    return reinterpret_cast<uint32_t *>(device.deviceContext.memory + index * contextSize_);
  }

  void buildSlotContext(Device &device, uint32_t *slot, unsigned entries) {
    memset(slot, 0, contextSize_);
    slot[0] = (device.route & 0xfffff) | ((device.speed & 0xf) << 20) |
              (device.hubMultiTt ? 1u << 25 : 0) | (device.hub ? 1u << 26 : 0) |
              ((entries & 0x1f) << 27);
    slot[1] = ((device.rootPort & 0xff) << 16) | ((device.hubPorts & 0xff) << 24);
    slot[2] = (device.ttHubSlot & 0xff) | ((device.ttPort & 0xff) << 8) |
              ((device.hub && (device.speed == 3) ? device.hubTtThink : 0) << 16);
  }

  unsigned endpointType(uint8_t address, uint8_t attributes) {
    auto transfer = attributes & 3;
    auto input = (address & 0x80) != 0;
    if (transfer == 0) {
      return 4;
    }
    if (transfer == 1) {
      return input ? 5 : 1;
    }
    if (transfer == 2) {
      return input ? 6 : 2;
    }
    return input ? 7 : 3;
  }

  unsigned encodedInterval(const Device &device, const Endpoint &endpoint) {
    if (endpoint.transferType() == kTransferBulk) {
      return 0;
    }
    if (device.speed >= 3) {
      return endpoint.interval ? endpoint.interval - 1 : 0;
    }
    unsigned value = std::max<unsigned>(1, endpoint.interval) * 8;
    unsigned exponent = 0;
    while ((1u << exponent) < value) {
      ++exponent;
    }
    return exponent ? exponent - 1 : 0;
  }

  void buildEndpointContext(Device &device, Endpoint &endpoint, uint32_t *context) {
    memset(context, 0, contextSize_);
    auto type = endpointType(endpoint.address, endpoint.attributes);
    auto interval = encodedInterval(device, endpoint);
    context[0] = ((endpoint.mult & 3) << 8) | ((interval & 0xff) << 16);
    context[1] = (3 << 1) | ((type & 7) << 3) | (endpoint.maxBurst << 8) |
                 (uint32_t{endpoint.maxPacket} << 16);
    auto dequeue = endpoint.ring.physical() | 1;
    context[2] = static_cast<uint32_t>(dequeue);
    context[3] = static_cast<uint32_t>(dequeue >> 32);
    context[4] =
        std::max<unsigned>(8, endpoint.maxPacket) | (uint32_t{endpoint.bytesPerInterval} << 16);
  }

  Endpoint *hubInterruptEndpoint(Device &device) {
    for (auto &interface : device.interfaces) {
      if (interface.classCode != 9) {
        continue;
      }
      for (auto address : interface.endpoints) {
        auto endpoint = findEndpoint(device, address);
        if (endpoint && (endpoint->address & 0x80) && endpoint->pollsIndefinitely()) {
          return endpoint;
        }
      }
    }
    return nullptr;
  }

  base::Async<bool> hubFeature(Device &hub, unsigned portNumber, uint16_t feature, bool set) {
    SetupPacket setup{0x23, set ? kRequestSetFeature : kRequestClearFeature, feature,
                      static_cast<uint16_t>(portNumber), 0};
    auto result = co_await controlTransfer(hub, setup, nullptr);
    co_return result.ok;
  }

  base::Async<uint32_t> hubPortStatus(Device &hub, unsigned portNumber) {
    uint8_t bytes[4] = {};
    SetupPacket setup{0xa3, 0, 0, static_cast<uint16_t>(portNumber), sizeof(bytes)};
    auto result = co_await controlTransfer(hub, setup, bytes);
    if (!result.ok || (result.transferred < sizeof(bytes))) {
      co_return 0xffffffffu;
    }
    co_return uint32_t{bytes[0]} | (uint32_t{bytes[1]} << 8) | (uint32_t{bytes[2]} << 16) |
        (uint32_t{bytes[3]} << 24);
  }

  base::Async<bool> clearHubChanges(Device &hub, unsigned portNumber, uint32_t status) {
    auto changes = status >> 16;
    for (unsigned bit = 0; bit < 8; ++bit) {
      if ((changes & (1u << bit)) &&
          !(co_await hubFeature(
              hub, portNumber, static_cast<uint16_t>(kFeaturePortConnectionChange + bit), false))) {
        co_return false;
      }
    }
    co_return true;
  }

  base::Async<unsigned> resetHubPort(Device &hub, unsigned portNumber) {
    if (!(co_await hubFeature(hub, portNumber, kFeaturePortReset, true))) {
      co_return 0;
    }
    for (unsigned attempt = 0; attempt < 100; ++attempt) {
      (void)co_await delay(10000);
      auto status = co_await hubPortStatus(hub, portNumber);
      if ((status == 0xffffffffu) || !(status & kHubPortConnected)) {
        co_return 0;
      }
      if ((status & kHubPortEnabled) || (status & (1u << 20))) {
        (void)co_await clearHubChanges(hub, portNumber, status);
        if (hub.hubSuperSpeed) {
          co_return 4;
        }
        if (status & kHubPortHighSpeed) {
          co_return 3;
        }
        co_return (status & kHubPortLowSpeed) ? 2 : 1;
      }
    }
    co_return 0;
  }

  Device *childOn(Device &hub, unsigned portNumber) {
    for (auto &candidate : devices_) {
      if (candidate->connected && (candidate->parent == &hub) &&
          (candidate->parentPort == portNumber)) {
        return candidate.get();
      }
    }
    return nullptr;
  }

  base::Async<bool> handleHubPort(Device &hub, unsigned portNumber) {
    auto status = co_await hubPortStatus(hub, portNumber);
    if (status == 0xffffffffu) {
      co_return false;
    }
    (void)co_await clearHubChanges(hub, portNumber, status);

    auto existing = childOn(hub, portNumber);
    if (!(status & kHubPortConnected)) {
      if (existing) {
        (void)co_await removeDevice(*existing);
      }
      co_return true;
    }
    if (existing) {
      co_return true;
    }

    auto speed = co_await resetHubPort(hub, portNumber);
    if (!speed) {
      co_return false;
    }
    auto child = co_await enumeratePort(hub.rootPort, &hub, portNumber, speed);
    if (!child) {
      co_return false;
    }
    co_return co_await acceptDevice(std::move(child));
  }

  base::Task monitorHub(Device &hub, Endpoint &endpoint) {
    std::vector<uint8_t> changes((hub.hubPorts + 1 + 7) / 8);
    while (hub.connected) {
      std::fill(changes.begin(), changes.end(), 0);
      auto result = co_await endpointTransfer(hub, endpoint, changes.data(), changes.size());
      if (result.canceled || !hub.connected) {
        co_return;
      }
      if (!result.ok) {
        if (result.stalled) {
          (void)co_await clearEndpointHalt(hub, endpoint);
        }
        (void)co_await delay(100000);
        continue;
      }
      for (unsigned portNumber = 1; portNumber <= hub.hubPorts; ++portNumber) {
        if (changes[portNumber / 8] & (1u << (portNumber % 8))) {
          (void)co_await handleHubPort(hub, portNumber);
        }
      }
    }
  }

  base::Async<bool> configureHub(Device &hub) {
    auto endpoint = hubInterruptEndpoint(hub);
    if (!endpoint) {
      co_return false;
    }

    hub.hubSuperSpeed = hub.speed >= 4;
    uint8_t descriptor[64] = {};
    auto descriptorType = hub.hubSuperSpeed ? kDescriptorSuperSpeedHub : kDescriptorHub;
    SetupPacket getHub{0xa0, kRequestGetDescriptor, static_cast<uint16_t>(descriptorType << 8), 0,
                       sizeof(descriptor)};
    auto result = co_await controlTransfer(hub, getHub, descriptor);
    if (!result.ok || (result.transferred < 7) || (descriptor[1] != descriptorType) ||
        !descriptor[2]) {
      co_return false;
    }

    hub.hub = true;
    hub.hubPorts = descriptor[2];
    auto characteristics = descriptor[3] | (uint16_t{descriptor[4]} << 8);
    hub.hubTtThink = (characteristics >> 5) & 3;
    for (const auto &interface : hub.interfaces) {
      if (interface.classCode == 9) {
        hub.hubMultiTt = !hub.hubSuperSpeed && (interface.protocol == 2);
        break;
      }
    }
    if (hub.hubSuperSpeed) {
      SetupPacket setDepth{0x20, kRequestSetHubDepth, static_cast<uint16_t>(hub.tier), 0, 0};
      if (!(co_await controlTransfer(hub, setDepth, nullptr)).ok) {
        co_return false;
      }
    }

    memset(hub.inputContext.memory, 0, kPageSize);
    inputContext(hub, 0)[1] = 1;
    buildSlotContext(hub, inputContext(hub, 1),
                     static_cast<unsigned>(deviceContext(hub, 0)[0] >> 27));
    auto evaluated = co_await command(
        {hub.inputContext.physical, 0, trbType(kTrbEvaluateContext) | (hub.slot << 24)});
    if (!evaluated.ok) {
      co_return false;
    }

    for (unsigned portNumber = 1; portNumber <= hub.hubPorts; ++portNumber) {
      if (!(co_await hubFeature(hub, portNumber, kFeaturePortPower, true))) {
        co_return false;
      }
    }
    (void)co_await delay(std::max<uint64_t>(2000, uint64_t{descriptor[5]} * 2000));
    for (unsigned portNumber = 1; portNumber <= hub.hubPorts; ++portNumber) {
      (void)co_await handleHubPort(hub, portNumber);
    }
    executor_.spawn(monitorHub(hub, *endpoint));
    co_return true;
  }

  // The speed identifiers the port status register reports, in its order.
  static const char *speedName(unsigned speed) {
    switch (speed) {
    case 1:
      return "full speed";
    case 2:
      return "low speed";
    case 3:
      return "high speed";
    case 4:
      return "SuperSpeed";
    case 5:
      return "SuperSpeed+";
    default:
      return "an unnamed speed";
    }
  }

  base::Async<bool> acceptDevice(std::unique_ptr<Device> device) {
    auto raw = device.get();
    devices_.push_back(std::move(device));
    auto published = co_await publishInterfaces(*raw);

    // The speed belongs in the line a disk is announced on. What a volume costs to read is mostly
    // this number, and a device that negotiated lower than its port can carry looks identical here
    // otherwise -- it is simply slow, somewhere else, much later.
    base::logInfo("%s port %u has USB %04x:%04x at %s with %u published interface(s).",
                  name_.c_str(), raw->rootPort, raw->vendor, raw->product, speedName(raw->speed),
                  published);
    if (hubInterruptEndpoint(*raw) && !(co_await configureHub(*raw))) {
      base::logError("%s could not configure the hub on root port %u.", name_.c_str(),
                     raw->rootPort);
      (void)co_await removeDevice(*raw);
      co_return false;
    }
    co_return true;
  }

  base::Async<std::unique_ptr<Device>> enumeratePort(unsigned rootPort, Device *parent = nullptr,
                                                     unsigned parentPort = 0,
                                                     unsigned childSpeed = 0) {
    if (!parent) {
      if (!resetPort(rootPort)) {
        co_return nullptr;
      }
      childSpeed = (port(rootPort) >> 10) & 0xf;
    } else if (!parentPort || (parentPort > 15) || (parent->tier >= 5)) {
      co_return nullptr;
    }

    auto enabled = co_await command({0, 0, trbType(kTrbEnableSlot)});
    if (!enabled.ok || !enabled.slot || (enabled.slot > slots_)) {
      co_return nullptr;
    }

    auto device = std::make_unique<Device>(executor_);
    device->slot = enabled.slot;
    device->rootPort = rootPort;
    device->parent = parent;
    device->parentPort = parentPort;
    device->tier = parent ? parent->tier + 1 : 0;
    device->route = parent ? parent->route | (parentPort << (parent->tier * 4)) : 0;
    device->speed = childSpeed;
    if (parent && (childSpeed <= 2)) {
      if (parent->speed == 3) {
        device->ttHubSlot = parent->slot;
        device->ttPort = parentPort;
      } else {
        device->ttHubSlot = parent->ttHubSlot;
        device->ttPort = parent->ttPort;
      }
    }
    device->deviceContext = pool_.allocate(kPageSize, kPageSize, kBoundary);
    device->inputContext = pool_.allocate(kPageSize, kPageSize, kBoundary);
    device->bounce = pool_.allocate(kBounceSize, 64, kBoundary);
    device->control.dci = 1;
    device->control.maxPacket = device->speed >= 4 ? 512 : (device->speed == 3 ? 64 : 8);
    if (!device->deviceContext.memory || !device->inputContext.memory || !device->bounce.memory ||
        !device->control.ring.create(pool_)) {
      co_await command({0, 0, trbType(kTrbDisableSlot) | (device->slot << 24)});
      co_return nullptr;
    }

    reinterpret_cast<uint64_t *>(dcbaa_.memory)[device->slot] = device->deviceContext.physical;
    memset(device->inputContext.memory, 0, kPageSize);
    inputContext(*device, 0)[1] = 3;
    buildSlotContext(*device, inputContext(*device, 1), 1);
    buildEndpointContext(*device, device->control, inputContext(*device, 2));

    auto addressed = co_await command(
        {device->inputContext.physical, 0, trbType(kTrbAddressDevice) | (device->slot << 24)});
    if (!addressed.ok) {
      co_await command({0, 0, trbType(kTrbDisableSlot) | (device->slot << 24)});
      co_return nullptr;
    }
    device->address = static_cast<uint8_t>(deviceContext(*device, 0)[3] >> 24);

    uint8_t descriptor[18] = {};
    SetupPacket getDevice{0x80, kRequestGetDescriptor,
                          static_cast<uint16_t>(kDescriptorDevice << 8), 0, sizeof(descriptor)};
    auto gotDevice = co_await controlTransfer(*device, getDevice, descriptor);
    if (!gotDevice.ok || (gotDevice.transferred < sizeof(descriptor)) || (descriptor[1] != 1)) {
      co_await command({0, 0, trbType(kTrbDisableSlot) | (device->slot << 24)});
      co_return nullptr;
    }
    device->deviceClass = descriptor[4];
    device->deviceSubclass = descriptor[5];
    device->deviceProtocol = descriptor[6];
    device->vendor = descriptor[8] | (uint16_t{descriptor[9]} << 8);
    device->product = descriptor[10] | (uint16_t{descriptor[11]} << 8);
    device->release = descriptor[12] | (uint16_t{descriptor[13]} << 8);

    auto packet = device->speed >= 4 ? 512u : descriptor[7];
    if (packet && (packet != device->control.maxPacket)) {
      device->control.maxPacket = static_cast<uint16_t>(packet);
      memset(device->inputContext.memory, 0, kPageSize);
      inputContext(*device, 0)[1] = 1 << 1;
      buildEndpointContext(*device, device->control, inputContext(*device, 2));
      auto evaluated = co_await command(
          {device->inputContext.physical, 0, trbType(kTrbEvaluateContext) | (device->slot << 24)});
      if (!evaluated.ok) {
        co_await command({0, 0, trbType(kTrbDisableSlot) | (device->slot << 24)});
        co_return nullptr;
      }
    }

    uint8_t header[9] = {};
    SetupPacket getHeader{0x80, kRequestGetDescriptor,
                          static_cast<uint16_t>(kDescriptorConfiguration << 8), 0, sizeof(header)};
    auto gotHeader = co_await controlTransfer(*device, getHeader, header);
    auto total = static_cast<size_t>(header[2] | (uint16_t{header[3]} << 8));
    if (!gotHeader.ok || (gotHeader.transferred < sizeof(header)) || (total < sizeof(header)) ||
        (total > 4096)) {
      co_await command({0, 0, trbType(kTrbDisableSlot) | (device->slot << 24)});
      co_return nullptr;
    }

    std::vector<uint8_t> configuration(total);
    SetupPacket getConfiguration{0x80, kRequestGetDescriptor,
                                 static_cast<uint16_t>(kDescriptorConfiguration << 8), 0,
                                 static_cast<uint16_t>(total)};
    auto gotConfiguration =
        co_await controlTransfer(*device, getConfiguration, configuration.data());
    if (!gotConfiguration.ok || (gotConfiguration.transferred < total)) {
      co_await command({0, 0, trbType(kTrbDisableSlot) | (device->slot << 24)});
      co_return nullptr;
    }
    device->configuration = configuration[5];

    Interface *current = nullptr;
    Endpoint *previousEndpoint = nullptr;
    for (size_t at = 0; at + 2 <= total;) {
      auto length = configuration[at];
      auto type = configuration[at + 1];
      if ((length < 2) || (at + length > total)) {
        break;
      }
      if ((type == kDescriptorInterface) && (length >= 9)) {
        current = nullptr;
        previousEndpoint = nullptr;
        if (configuration[at + 3] == 0) {
          device->interfaces.emplace_back();
          current = &device->interfaces.back();
          current->number = configuration[at + 2];
          current->alternate = configuration[at + 3];
          current->classCode = configuration[at + 5];
          current->subclass = configuration[at + 6];
          current->protocol = configuration[at + 7];
        }
      } else if ((type == kDescriptorEndpoint) && (length >= 7) && current) {
        auto attributes = configuration[at + 3];
        if ((attributes & 3) == kTransferIsochronous) {
          previousEndpoint = nullptr;
        } else {
          device->endpoints.emplace_back();
          auto &endpoint = device->endpoints.back();
          endpoint.address = configuration[at + 2];
          endpoint.attributes = attributes;
          auto maximum = configuration[at + 4] | (uint16_t{configuration[at + 5]} << 8);
          endpoint.maxPacket = maximum & 0x7ff;
          endpoint.mult = static_cast<uint8_t>((maximum >> 11) & 3);
          endpoint.interval = configuration[at + 6];
          endpoint.dci = (endpoint.address & 0xf) * 2 + ((endpoint.address & 0x80) ? 1 : 0);
          if (!endpoint.dci || (endpoint.dci >= 32) || !endpoint.ring.create(pool_)) {
            co_await command({0, 0, trbType(kTrbDisableSlot) | (device->slot << 24)});
            co_return nullptr;
          }
          current->endpoints.push_back(endpoint.address);
          previousEndpoint = &endpoint;
        }
      } else if ((type == kDescriptorSsCompanion) && (length >= 6) && previousEndpoint) {
        previousEndpoint->maxBurst = configuration[at + 2];
        previousEndpoint->mult = configuration[at + 3] & 3;
        previousEndpoint->bytesPerInterval =
            configuration[at + 4] | (uint16_t{configuration[at + 5]} << 8);
      }
      at += length;
    }

    unsigned entries = 1;
    memset(device->inputContext.memory, 0, kPageSize);
    inputContext(*device, 0)[1] = 1;
    for (auto &endpoint : device->endpoints) {
      // Here rather than where the endpoint descriptor was read, because a SuperSpeed companion
      // descriptor follows the endpoint it belongs to and is what says how much one interval
      // carries. A page covers any of that, and any report a class driver asks for in one go.
      if (endpoint.pollsIndefinitely()) {
        endpoint.bounce = pool_.allocate(kPageSize, 64, kBoundary);
        endpoint.lock = std::make_unique<base::AsyncMutex>(executor_);
        if (!endpoint.bounce.memory) {
          co_await command({0, 0, trbType(kTrbDisableSlot) | (device->slot << 24)});
          co_return nullptr;
        }
      }
      inputContext(*device, 0)[1] |= 1u << endpoint.dci;
      entries = std::max(entries, endpoint.dci);
      buildEndpointContext(*device, endpoint, inputContext(*device, endpoint.dci + 1));
    }
    buildSlotContext(*device, inputContext(*device, 1), entries);
    auto configured = co_await command(
        {device->inputContext.physical, 0, trbType(kTrbConfigureEndpoint) | (device->slot << 24)});
    if (!configured.ok) {
      co_await command({0, 0, trbType(kTrbDisableSlot) | (device->slot << 24)});
      co_return nullptr;
    }

    SetupPacket select{0x00, kRequestSetConfiguration, device->configuration, 0, 0};
    auto selected = co_await controlTransfer(*device, select, nullptr);
    if (!selected.ok) {
      co_await command({0, 0, trbType(kTrbDisableSlot) | (device->slot << 24)});
      co_return nullptr;
    }
    co_return device;
  }

  // A root port does not say what is plugged into it the moment the controller starts running. USB
  // debounces a connection for 100 ms before it counts, and a SuperSpeed port spends about that
  // long training its link, so the first look at a machine that has a disk in it sees an empty one.
  // That is not a missed device the hot-plug path quietly picks up later: the report at the end of
  // this scan is what tells the manager the machine is enumerated, and mounting the system volume
  // waits on it. A disk that arrives after it arrives after the boot has given up.
  //
  // So sample until the deadline rather than once. How long a port takes belongs to the device and
  // the cable rather than to anything this driver can name in advance, and one fixed wait chosen to
  // be long enough is the same guess with less of it visible. A machine with nothing plugged in
  // pays the deadline once, at boot.
  static constexpr uint64_t kPortPollInterval = 20000;
  static constexpr uint64_t kPortSettleDeadline = 500000;

  base::Task initialScan() {
    std::vector<bool> attempted(ports_ + 1, false);

    for (uint64_t waited = 0; waited < kPortSettleDeadline; waited += kPortPollInterval) {
      (void)co_await delay(kPortPollInterval);

      for (unsigned portNumber = 1; portNumber <= ports_; ++portNumber) {
        if (attempted[portNumber] || !(port(portNumber) & kPortConnected)) {
          continue;
        }

        // Once per port however long the rest of the scan takes: a port that would not enumerate is
        // not worth asking again every interval, and hot plug is what a later attempt would be.
        attempted[portNumber] = true;

        auto device = co_await enumeratePort(portNumber);
        if (!device) {
          base::logError("%s could not enumerate root port %u.", name_.c_str(), portNumber);
          continue;
        }
        (void)co_await acceptDevice(std::move(device));
      }
    }

    auto response = co_await manager_->enumeratedRequest().send();
    if (!response.ok()) {
      base::logError("%s could not complete its initial scan.", name_.c_str());
    }
    initialScanComplete_ = true;
    if (portChangePending_ && !rootChangeRunning_) {
      rootChangeRunning_ = true;
      executor_.spawn(serviceRootChanges());
    }
    co_return;
  }

  Device *rootDevice(unsigned portNumber) {
    for (auto &device : devices_) {
      if (device->connected && !device->parent && (device->rootPort == portNumber)) {
        return device.get();
      }
    }
    return nullptr;
  }

  base::Task serviceRootChanges() {
    while (portChangePending_) {
      portChangePending_ = false;
      for (unsigned portNumber = 1; portNumber <= ports_; ++portNumber) {
        auto status = port(portNumber);
        if (status & kPortChangeBits) {
          writePort(portNumber, (status & kPortNeutral) | (status & kPortChangeBits));
        }
        auto existing = rootDevice(portNumber);
        if (!(status & kPortConnected)) {
          if (existing) {
            (void)co_await removeDevice(*existing);
          }
          continue;
        }
        if (existing) {
          continue;
        }
        auto device = co_await enumeratePort(portNumber);
        if (!device || !(co_await acceptDevice(std::move(device)))) {
          base::logError("%s could not enumerate hot-plugged root port %u.", name_.c_str(),
                         portNumber);
        }
      }
    }
    rootChangeRunning_ = false;
    if (portChangePending_) {
      rootChangeRunning_ = true;
      executor_.spawn(serviceRootChanges());
    }
  }

  static std::string hex(unsigned value, unsigned digits) {
    static const char characters[] = "0123456789abcdef";
    std::string result(digits, '0');
    while (digits) {
      result[--digits] = characters[value & 0xf];
      value >>= 4;
    }
    return result;
  }

  base::Async<unsigned> publishInterfaces(Device &device) {
    unsigned published = 0;
    for (auto &interface : device.interfaces) {
      if (interface.classCode == 9) {
        continue;
      }

      auto pair = base::Channel::create();
      auto service = std::make_unique<UsbService>(*this, device, interface);
      auto server =
          std::make_unique<rpc::UsbDevice::Server>(executor_, pair.first.handle(), *service);
      server->start();

      auto request = manager_->publishRequest();
      request.setParent(node_);
      auto childName = name_ + "/port" + std::to_string(device.rootPort) + "/interface" +
                       std::to_string(interface.number);
      request.setName(capnp::Text::Reader(childName.data(), childName.size()));

      std::vector<std::string> identifiers;
      identifiers.push_back("usb:" + hex(device.vendor, 4) + ":" + hex(device.product, 4) + ":" +
                            hex(interface.number, 2));
      identifiers.push_back("usb-device:" + hex(device.vendor, 4) + ":" + hex(device.product, 4));
      identifiers.push_back("usb-class:" + hex(interface.classCode, 2) + ":" +
                            hex(interface.subclass, 2) + ":" + hex(interface.protocol, 2));
      auto names = request.initIdentifiers(static_cast<unsigned>(identifiers.size()));
      for (unsigned i = 0; i < identifiers.size(); ++i) {
        names.set(i, capnp::Text::Reader(identifiers[i].data(), identifiers[i].size()));
      }
      request.initRegisters(0);
      request.setInterruptNumber(0);
      request.setInterruptFlags(0);
      request.setMessageRequester(0xffffffffu);
      request.handles.transport = pair.second.release();
      auto response = co_await request.send();
      if (!response.ok()) {
        continue;
      }
      interface.publication = response.results().getDeviceId();
      interface.transport = interfaceChannels_.size();
      interfaceChannels_.push_back(std::move(pair.first));
      usbServices_.push_back(std::move(service));
      usbServers_.push_back(std::move(server));
      ++published;
    }
    co_return published;
  }

  base::Executor &executor_;
  base::AsyncMutex commandLock_;
  std::string name_;
  uint32_t node_ = 0;

  base::Pageset registers_;
  base::Vmar registerMapping_;
  base::Pageset dma_;
  base::Vmar dmaMapping_;
  base::Interrupt interrupt_;
  base::Channel told_;
  pci::Function pci_;
  std::vector<base::Pageset> barPages_;
  std::vector<base::Vmar> barMappings_;
  volatile uint8_t *bars_[6] = {};

  volatile uint8_t *controller_ = nullptr;
  volatile uint8_t *operational_ = nullptr;
  volatile uint8_t *runtime_ = nullptr;
  volatile uint8_t *interrupter_ = nullptr;
  volatile uint8_t *doorbells_ = nullptr;
  unsigned version_ = 0;
  unsigned ports_ = 0;
  unsigned slots_ = 0;
  unsigned scratchpads_ = 0;
  unsigned contextSize_ = 32;
  bool wide_ = false;
  uint64_t poolAddress_ = 0;

  DmaPool pool_;
  DmaPool::Allocation dcbaa_;
  DmaPool::Allocation scratchpadArray_;
  DmaPool::Allocation erst_;
  ProducerRing commandRing_;
  EventRing eventRing_;
  Completion commandCompletion_;
  Endpoint *activeTransfers_[kMaximumSlots + 1][32] = {};
  bool portChangePending_ = false;
  bool initialScanComplete_ = false;
  bool rootChangeRunning_ = false;
  uint64_t completionSerial_ = 0;

  base::Channel provider_;
  BusCallers busCallers_;
  std::unique_ptr<rpc::DeviceProvider::Server> providerServer_;
  std::unique_ptr<base::rpc::Client> managerTransport_;
  std::unique_ptr<rpc::DeviceManager::Client> manager_;
  std::vector<std::unique_ptr<Device>> devices_;
  std::vector<base::Channel> interfaceChannels_;
  std::vector<std::unique_ptr<UsbService>> usbServices_;
  std::vector<std::unique_ptr<rpc::UsbDevice::Server>> usbServers_;

  friend class UsbService;
};

class BufferWindow {
public:
  BufferWindow(PagesetHandle handle, size_t extent, bool writable) {
    auto rounded = alignUp(extent, kPageSize);
    pages_ = base::Pageset(base::PagesetRef(handle, rounded));
    mapping_ = base::Vmar::reserve(kCurrentAddressSpace, rounded);
    auto mapped = mapping_.map(pages_, rounded,
                               writable ? MemoryPermissions::kReadWrite : MemoryPermissions::kRead,
                               MemoryCache::kWriteBack, 0, mapping_.start());
    memory_ = reinterpret_cast<uint8_t *>(mapped);
  }
  uint8_t *memory() const { return memory_; }

private:
  base::Pageset pages_;
  base::Vmar mapping_;
  uint8_t *memory_ = nullptr;
};

base::rpc::Handled UsbService::info(InfoContext context) {
  auto result = context.results().initInterface();
  result.setDeviceVendor(device_.vendor);
  result.setDeviceProduct(device_.product);
  result.setDeviceRelease(device_.release);
  result.setDeviceClass(device_.deviceClass);
  result.setDeviceSubclass(device_.deviceSubclass);
  result.setDeviceProtocol(device_.deviceProtocol);
  result.setAddress(device_.address);
  result.setConfiguration(device_.configuration);
  result.setInterfaceNumber(interface_.number);
  result.setAlternateSetting(interface_.alternate);
  result.setInterfaceClass(interface_.classCode);
  result.setInterfaceSubclass(interface_.subclass);
  result.setInterfaceProtocol(interface_.protocol);
  switch (device_.speed) {
  case 1:
    result.setSpeed(::UsbSpeed::FULL);
    break;
  case 2:
    result.setSpeed(::UsbSpeed::LOW);
    break;
  case 3:
    result.setSpeed(::UsbSpeed::HIGH);
    break;
  case 4:
    result.setSpeed(::UsbSpeed::SUPER);
    break;
  case 5:
    result.setSpeed(::UsbSpeed::SUPER_PLUS);
    break;
  default:
    result.setSpeed(::UsbSpeed::UNKNOWN);
    break;
  }

  auto endpoints = result.initEndpoints(static_cast<unsigned>(interface_.endpoints.size()));
  for (unsigned i = 0; i < interface_.endpoints.size(); ++i) {
    auto endpoint = controller_.findEndpoint(device_, interface_.endpoints[i]);
    endpoints[i].setAddress(endpoint->address);
    endpoints[i].setAttributes(endpoint->attributes);
    endpoints[i].setMaxPacketSize(endpoint->maxPacket);
    endpoints[i].setInterval(endpoint->interval);
    endpoints[i].setMaxBurst(endpoint->maxBurst);
    endpoints[i].setMult(endpoint->mult);
    endpoints[i].setBytesPerInterval(endpoint->bytesPerInterval);
  }
  context.reply();
  co_return;
}

base::rpc::Handled UsbService::control(ControlContext context) {
  auto params = context.params();
  auto length = static_cast<size_t>(params.getLength());
  auto offset = static_cast<size_t>(params.getOffset());
  auto input = (params.getRequestType() & 0x80) != 0;
  if ((length > 0xffff) || (offset > std::numeric_limits<size_t>::max() - length)) {
    context.fail(SystemCallError::kOutOfBounds);
    co_return;
  }
  try {
    std::unique_ptr<BufferWindow> window;
    if (length) {
      window = std::make_unique<BufferWindow>(context.paramHandles.buffer, offset + length, input);
    }
    SetupPacket setup{params.getRequestType(), params.getRequest(), params.getValue(),
                      params.getIndex(), static_cast<uint16_t>(length)};
    auto result = co_await controller_.controlTransfer(
        device_, setup, length ? window->memory() + offset : nullptr);
    if (!result.ok) {
      context.fail(result.canceled   ? SystemCallError::kCanceled
                   : result.stalled  ? SystemCallError::kNotReady
                   : result.timedOut ? SystemCallError::kTimedOut
                                     : SystemCallError::kUnexpected);
      co_return;
    }
    context.results().setTransferred(result.transferred);
    context.reply();
  } catch (...) {
    context.fail(SystemCallError::kAccess);
  }
  co_return;
}

base::rpc::Handled UsbService::transfer(TransferContext context) {
  auto params = context.params();
  auto endpoint = controller_.findEndpoint(device_, params.getEndpoint());
  if (!endpoint ||
      (std::find(interface_.endpoints.begin(), interface_.endpoints.end(), params.getEndpoint()) ==
       interface_.endpoints.end()) ||
      (endpoint->transferType() == kTransferIsochronous)) {
    context.fail(SystemCallError::kInvalid);
    co_return;
  }

  auto length = static_cast<size_t>(params.getLength());
  auto offset = static_cast<size_t>(params.getOffset());
  auto capacity = Controller::transferBuffer(device_, *endpoint).size;
  if (!length || (length > capacity) || (offset > std::numeric_limits<size_t>::max() - length)) {
    context.fail(SystemCallError::kOutOfBounds);
    co_return;
  }
  try {
    BufferWindow window(context.paramHandles.buffer, offset + length,
                        (endpoint->address & 0x80) != 0);
    auto result =
        co_await controller_.endpointTransfer(device_, *endpoint, window.memory() + offset, length);
    if (!result.ok) {
      context.fail(result.canceled   ? SystemCallError::kCanceled
                   : result.stalled  ? SystemCallError::kNotReady
                   : result.timedOut ? SystemCallError::kTimedOut
                                     : SystemCallError::kUnexpected);
      co_return;
    }
    context.results().setTransferred(result.transferred);
    context.reply();
  } catch (...) {
    context.fail(SystemCallError::kAccess);
  }
  co_return;
}

base::rpc::Handled UsbService::clearHalt(ClearHaltContext context) {
  auto endpoint = controller_.findEndpoint(device_, context.params().getEndpoint());
  if (!endpoint || (std::find(interface_.endpoints.begin(), interface_.endpoints.end(),
                              context.params().getEndpoint()) == interface_.endpoints.end())) {
    context.fail(SystemCallError::kInvalid);
    co_return;
  }
  if (!(co_await controller_.clearEndpointHalt(device_, *endpoint))) {
    context.fail(SystemCallError::kUnexpected);
    co_return;
  }
  context.reply();
  co_return;
}

class ProviderImplementation : public rpc::Provider::Service {
public:
  ProviderImplementation(base::Executor &executor, Controller &controller)
      : executor_(executor), controller_(controller) {}

  base::rpc::Handled connect(ConnectContext context) override {
    auto server = std::make_unique<rpc::DriverProvider::Server>(
        executor_, context.paramHandles.client, controller_);
    server->start();
    callers_.push_back(std::move(server));
    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  Controller &controller_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace desktop::xhci

int main(int, char *[], char *[]) {
  auto provider = desktop::base::providerChannel();
  if (!provider.isValid()) {
    return 1;
  }
  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }
  desktop::xhci::Controller controller(executor);
  desktop::xhci::ProviderImplementation answering(executor, controller);
  desktop::rpc::Provider::Server server(executor, provider, answering);
  server.start();
  executor.run();
  return 1;
}

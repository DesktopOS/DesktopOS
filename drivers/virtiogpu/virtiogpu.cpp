/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Virtio GPU driver
 *   Desktop Drivers
 **********************************************************/
#include "../virtio/pci.h"
#include "../virtio/queue.h"
#include "../virtio/transport.h"
#include "protocol.h"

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
#include <base/vmar.h>
#include <device.capnp.h>
#include <device.rpc.h>
#include <display.capnp.h>
#include <display.rpc.h>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <string_view>
#include <vector>

// A display, which on both machines is the same virtio device on a different bus -- virtio-gpu-pci
// on the PC and virtio-gpu-device on the virt board, exactly as the block and entropy drivers span
// the two. What it serves is <drivers/display.capnp>: a pageset of pixels and a way to say which
// part of them changed.
//
// Only the 2D commands. A 3D context is a command stream and a different device to drive, and what
// a console needs is somewhere to put pixels.
namespace {

constexpr size_t kPageSize = 0x1000;

// The control queue, which is the only one this uses. The cursor queue is queue one and needs a
// cursor to put on it.
constexpr uint16_t kControlQueue = 0;

// Bounded well below what any device offers. One command is outstanding at a time here -- every one
// of them is a round trip the caller waits for -- so the ring exists to be a ring.
constexpr uint16_t kQueueSize = 8;

// The picture. Fixed rather than taken from the device: a display's preferred mode on the virt
// board is whatever QEMU's default happens to be, and a console that changed size with it would be
// a console whose layout depended on a command line. Asking the device is still worth doing -- see
// readDisplayInfo -- because a mode larger than the device supports is one that shows nothing.
//
// Its pages are scattered rather than one allocator block. At four bytes per pixel this mode is
// nearly twenty-five megabytes, which would otherwise require a thirty-two-megabyte order thirteen
// allocation from an allocator deliberately capped at order ten.
constexpr uint32_t kWidth = 2560;
constexpr uint32_t kHeight = 1920;
constexpr uint32_t kBytesPerPixel = 4;
constexpr uint32_t kStride = kWidth * kBytesPerPixel;
constexpr size_t kFrameSize = static_cast<size_t>(kStride) * kHeight;
constexpr size_t kFramePages = (kFrameSize + kPageSize - 1) / kPageSize;

// Where in the DMA pool the rings stop and the command buffers begin. Most commands fit in their
// header, but attach-backing carries one entry per physical run. Reserving for the worst case --
// every framebuffer page separate -- keeps fragmentation from changing whether the command fits.
constexpr size_t kAttachCommandSize = sizeof(desktop::virtiogpu::ResourceAttachBacking) +
                                      kFramePages * sizeof(desktop::virtiogpu::MemoryEntry);
constexpr size_t kRequestOffset = kPageSize;
constexpr size_t kRequestExtent = (kAttachCommandSize + kPageSize - 1) & ~(kPageSize - 1);
constexpr size_t kResponseOffset = kRequestOffset + kRequestExtent;
constexpr size_t kResponseExtent = kPageSize;

static_assert(kFrameSize % kPageSize == 0);

// The one resource this creates. Resource zero is reserved by the protocol to mean "none", which is
// what a scanout is set to in order to turn it off.
constexpr uint32_t kResourceId = 1;
constexpr uint32_t kScanoutId = 0;

// One device this driver took.
struct BoundDevice {
  std::string name;

  desktop::virtio::Transport *transport = nullptr;
  desktop::virtio::MmioTransport mmio;
  desktop::virtio::PciTransport pci;
  desktop::virtio::Queue queue;

  std::vector<desktop::base::Pageset> regions;
  std::vector<desktop::base::Vmar> regionMappings;
  volatile uint8_t *bars[6] = {};

  bool onPci = false;
  uint64_t messageAddress = 0;
  uint32_t messageData = 0;

  desktop::base::Pageset registers;
  desktop::base::Vmar registerMapping;
  desktop::base::Interrupt interrupt;
  desktop::base::Pageset dma;
  desktop::base::Vmar dmaMapping;

  // Where a command is written and where its answer lands, in memory the device can reach.
  uint8_t *request = nullptr;
  uint64_t requestAddress = 0;
  uint8_t *response = nullptr;
  uint64_t responseAddress = 0;

  // The framebuffer, which is this driver's own rather than a share of the pool.
  //
  // Unlike the command pool, it need not be contiguous: attach-backing accepts a list of physical
  // runs. It is minted here against the scatter-memory right the manifest declares.
  desktop::base::Pageset frame;
  desktop::base::Vmar frameMapping;
  uint8_t *pixels = nullptr;
  size_t frameRuns = 0;

  desktop::base::Channel provider;
  std::unique_ptr<desktop::rpc::DeviceProvider::Server> providerServer;
  std::vector<std::unique_ptr<desktop::rpc::Display::Server>> callers;
};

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
} // namespace

// One command, sent and waited for.
//
// Every one of these is a round trip: a request buffer the device reads and a response buffer it
// writes, chained as one descriptor pair. That is slower than it could be and it is what the
// commands here are -- a mode is set once, and a flush is one command per frame rather than per
// pixel.
class Commands {
public:
  Commands(desktop::base::Executor &executor, BoundDevice &device)
      : executor_(executor), device_(device) {}

  // Sends `length` bytes of the request buffer and waits for `expected` bytes of answer. False when
  // the device refused, said something else, or the queue would not take the chain.
  desktop::base::Async<bool> send(size_t length, size_t expected) {
    if ((length > kRequestExtent) || (expected > kResponseExtent)) {
      desktop::base::logError("%s's command buffers are too small for a request.",
                              device_.name.c_str());
      co_return false;
    }

    desktop::virtio::Queue::Buffer buffers[2] = {
        {device_.requestAddress, static_cast<uint32_t>(length), false},
        {device_.responseAddress, static_cast<uint32_t>(expected), true},
    };

    // The answer is cleared before the device is asked, so that a response type read back is one
    // the device wrote rather than what the last command left there.
    __builtin_memset(device_.response, 0, expected);

    uint16_t head = 0;
    if (!device_.queue.offer(buffers, 2, head)) {
      co_return false;
    }

    device_.transport->notify(kControlQueue);

    for (;;) {
      auto status = co_await desktop::base::Awaitable(executor_, device_.interrupt.handle());
      if (status != desktop::SystemCallError::kSuccess) {
        co_return false;
      }

      // The device is told first and the kernel second. The device goes on asserting the line until
      // its interrupt status is acknowledged, so acknowledging the object first would unmask a line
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

    auto type = reinterpret_cast<const desktop::virtiogpu::Header *>(device_.response)->type;
    if (!desktop::virtiogpu::succeeded(type)) {
      desktop::base::logError("%s refused command with %x.", device_.name.c_str(), type);
      co_return false;
    }

    co_return true;
  }

  // The request buffer, as whatever command is being built in it.
  template <typename T> T &as(uint32_t type) {
    auto &command = *reinterpret_cast<T *>(device_.request);
    __builtin_memset(&command, 0, sizeof(T));
    command.header.type = type;
    return command;
  }

  // A command whose whole body is its header, which get-display-info is.
  void bare(uint32_t type) {
    auto &header = *reinterpret_cast<desktop::virtiogpu::Header *>(device_.request);
    __builtin_memset(&header, 0, sizeof(header));
    header.type = type;
  }

  const uint8_t *answer() const { return device_.response; }

private:
  desktop::base::Executor &executor_;
  BoundDevice &device_;
};

// What a caller gets when it opens a display.
class DisplayService : public desktop::rpc::Display::Service {
public:
  DisplayService(desktop::base::Executor &executor, BoundDevice &device)
      : device_(device), commands_(executor, device) {}

  desktop::base::rpc::Handled mode(ModeContext context) override {
    context.results().setWidth(kWidth);
    context.results().setHeight(kHeight);
    context.results().setStride(kStride);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled frame(FrameContext context) override {
    // A handle to the one pageset there is, duplicated per caller. There is one framebuffer and it
    // is the device's; two programs mapping it are two programs writing to one screen.
    desktop::PagesetHandle copy;
    auto duplicated = desktop::base::handleDuplicate(
        device_.frame.handle(),
        desktop::PagesetRights::kTransfer | desktop::PagesetRights::kRead |
            desktop::PagesetRights::kWrite | desktop::PagesetRights::kObserve,
        &copy);

    if (duplicated != desktop::SystemCallError::kSuccess) {
      context.fail(duplicated);
      co_return;
    }

    context.handles.pages = copy;
    context.results().setSize(kFrameSize);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled flush(FlushContext context) override {
    // Clipped rather than refused, so that a caller which rounded a rectangle outward does not have
    // to have got the arithmetic exactly right.
    auto x = context.params().getX();
    auto y = context.params().getY();

    if ((x >= kWidth) || (y >= kHeight)) {
      context.reply();
      co_return;
    }

    auto width = context.params().getWidth();
    auto height = context.params().getHeight();
    width = (width > kWidth - x) ? kWidth - x : width;
    height = (height > kHeight - y) ? kHeight - y : height;

    if (!width || !height) {
      context.reply();
      co_return;
    }

    // One command at a time. Every one of these is a round trip the caller waits for, and the
    // request buffer is one buffer -- so a second flush arriving mid-flight would be writing over
    // the command the device is reading.
    if (busy_) {
      context.fail(desktop::SystemCallError::kNotReady);
      co_return;
    }

    busy_ = true;

    // Two commands and not one. The pixels this process wrote are in its own memory, and the
    // device's copy of the resource is somewhere else -- transfer moves the rectangle across, and
    // flush is what puts the resource on the screen. Skipping the first shows the previous frame.
    auto &transfer = commands_.as<desktop::virtiogpu::TransferToHost2d>(
        desktop::virtiogpu::kCmdTransferToHost2d);
    transfer.rect = {x, y, width, height};
    transfer.offset =
        static_cast<uint64_t>(y) * kStride + static_cast<uint64_t>(x) * kBytesPerPixel;
    transfer.resourceId = kResourceId;

    if (!co_await commands_.send(sizeof(transfer), sizeof(desktop::virtiogpu::Header))) {
      busy_ = false;
      context.fail(desktop::SystemCallError::kUnexpected);
      co_return;
    }

    auto &shown =
        commands_.as<desktop::virtiogpu::ResourceFlush>(desktop::virtiogpu::kCmdResourceFlush);
    shown.rect = {x, y, width, height};
    shown.resourceId = kResourceId;

    if (!co_await commands_.send(sizeof(shown), sizeof(desktop::virtiogpu::Header))) {
      busy_ = false;
      context.fail(desktop::SystemCallError::kUnexpected);
      co_return;
    }

    busy_ = false;
    context.reply();
    co_return;
  }

private:
  BoundDevice &device_;
  Commands commands_;
  bool busy_ = false;
};

// The manager's end: one connect per caller, each getting a server of its own.
class DeviceServer : public desktop::rpc::DeviceProvider::Service {
public:
  DeviceServer(desktop::base::Executor &executor, BoundDevice &device)
      : executor_(executor), device_(device), service_(executor, device) {}

  desktop::base::rpc::Handled connect(ConnectContext context) override {
    auto server = std::make_unique<desktop::rpc::Display::Server>(
        executor_, context.paramHandles.client, service_);
    server->start();
    device_.callers.push_back(std::move(server));

    context.reply();
    co_return;
  }

private:
  desktop::base::Executor &executor_;
  BoundDevice &device_;
  DisplayService service_;
};

class VirtioGpu : public desktop::rpc::DriverProvider::Service {
public:
  explicit VirtioGpu(desktop::base::Executor &executor) : executor_(executor) {}

  desktop::base::rpc::Handled bind(BindContext context) override {
    auto description = context.params().getDevice();
    std::string name = description.getName().cStr();

    // Claimed first, so that every way out of here closes them. A decline leaves nothing behind.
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
          // An empty transport is the ordinary answer, not a fault: the virt board publishes
          // thirty-two of them whatever is plugged in.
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

    if (device->transport->deviceId() != desktop::virtio::Transport::kDeviceGpu) {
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

    // Everything above is the device; everything below is the picture, and it needs the queue that
    // start() built. A failure here is a device that answers nothing rather than one that answers
    // wrongly.
    if (!co_await present(*device)) {
      device->transport->fail();
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }

    auto pair = desktop::base::Channel::create();
    device->provider = std::move(pair.first);

    servers_.push_back(std::make_unique<DeviceServer>(executor_, *device));
    device->providerServer = std::make_unique<desktop::rpc::DeviceProvider::Server>(
        executor_, device->provider.handle(), *servers_.back());
    device->providerServer->start();

    desktop::base::logInfo(
        "Took %s: %ux%u, %llu bytes in %llu physical runs, interrupt %u.", name.c_str(), kWidth,
        kHeight, static_cast<unsigned long long>(kFrameSize),
        static_cast<unsigned long long>(device->frameRuns), description.getInterruptNumber());

    context.handles.provider = pair.second.release();
    devices_.push_back(std::move(device));
    context.reply();
    co_return;
  }

private:
  // Everything between reset and ready: features settled, the control queue laid out in memory the
  // device can reach, and the two command buffers.
  bool start(BoundDevice &device, ::Device::Reader description) {
    auto extent = static_cast<size_t>(description.getDmaSize());
    if (extent < kResponseOffset + kResponseExtent) {
      desktop::base::logError("%s was given too little memory to command it through.",
                              device.name.c_str());
      return false;
    }

    device.dmaMapping = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, extent);
    auto base = reinterpret_cast<uint8_t *>(
        device.dmaMapping.map(device.dma, extent, desktop::MemoryPermissions::kReadWrite,
                              desktop::MemoryCache::kWriteBack, 0, device.dmaMapping.start()));

    device.transport->begin();

    // After the reset and not before it: a device reset clears the MSI-X capability, so a function
    // programmed before begin() quietly falls back to a pin nothing routes.
    if (device.onPci) {
      const char *reason = nullptr;
      if (!device.pci.useMessageInterrupt(device.bars, device.messageAddress, device.messageData,
                                          reason)) {
        desktop::base::logError("%s could not be given an interrupt: %s.", device.name.c_str(),
                                reason);
        return false;
      }
    }

    // Nothing beyond the version bit. VIRGL is 3D and EDID is a way to ask what the monitor says it
    // is, and this asks the device directly instead.
    uint64_t settled = 0;
    if (!device.transport->negotiate(0, settled)) {
      desktop::base::logError("Could not agree on features with %s.", device.name.c_str());
      return false;
    }

    auto maximum = device.transport->queueSizeMax(kControlQueue);
    if (!maximum) {
      desktop::base::logError("%s has no control queue.", device.name.c_str());
      return false;
    }

    auto size = maximum < kQueueSize ? maximum : kQueueSize;
    if (!device.queue.create(size, base, description.getDmaAddress(), kRequestOffset)) {
      desktop::base::logError("%s's queue does not fit in the memory it was given.",
                              device.name.c_str());
      return false;
    }

    device.request = base + kRequestOffset;
    device.requestAddress = description.getDmaAddress() + kRequestOffset;
    device.response = base + kResponseOffset;
    device.responseAddress = description.getDmaAddress() + kResponseOffset;

    device.transport->startQueue(kControlQueue, size, device.queue.layout().descriptors,
                                 device.queue.layout().driverRing,
                                 device.queue.layout().deviceRing);
    device.transport->finish();
    return true;
  }

  // The picture: a resource, the memory behind it, and a scanout showing it.
  desktop::base::Async<bool> present(BoundDevice &device) {
    Commands commands(executor_, device);

    if (!co_await readDisplayInfo(commands, device)) {
      co_return false;
    }

    // A virtually contiguous framebuffer over individually allocated physical pages. The address
    // array has one entry per page in logical order, which is exactly the order attach-backing
    // describes to the device.
    auto system = desktop::base::systemHandle();
    if (!system.isValid()) {
      desktop::base::logError("Granted no system authority, so there is nowhere to put a picture.");
      co_return false;
    }

    std::vector<uintptr_t> addresses(kFramePages);
    try {
      device.frame =
          desktop::base::PagesetRef::createScatter(system, kFrameSize, 0, addresses.data());
      device.frameMapping = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, kFrameSize);
      device.pixels = reinterpret_cast<uint8_t *>(device.frameMapping.map(
          device.frame, kFrameSize, desktop::MemoryPermissions::kReadWrite,
          desktop::MemoryCache::kWriteBack, 0, device.frameMapping.start()));
    } catch (const std::exception &thrown) {
      desktop::base::logError("Could not make a framebuffer for %s: %s.", device.name.c_str(),
                              thrown.what());
      co_return false;
    }

    // Black rather than whatever the allocator handed over. A screen that has never been drawn to
    // should be a screen and not the contents of somebody's freed memory.
    __builtin_memset(device.pixels, 0, kFrameSize);

    auto &created =
        commands.as<desktop::virtiogpu::ResourceCreate2d>(desktop::virtiogpu::kCmdResourceCreate2d);
    created.resourceId = kResourceId;
    created.format = desktop::virtiogpu::kFormatB8G8R8X8;
    created.width = kWidth;
    created.height = kHeight;

    if (!co_await commands.send(sizeof(created), sizeof(desktop::virtiogpu::Header))) {
      co_return false;
    }

    // Build the protocol's scatter list in the request buffer itself. The kernel sorted the
    // physical pages, so a free run becomes one entry rather than one entry per page.
    auto &attached = commands.as<desktop::virtiogpu::ResourceAttachBacking>(
        desktop::virtiogpu::kCmdResourceAttachBacking);
    attached.resourceId = kResourceId;
    auto *entries = reinterpret_cast<desktop::virtiogpu::MemoryEntry *>(&attached + 1);

    for (auto address : addresses) {
      if (device.frameRuns &&
          (entries[device.frameRuns - 1].address + entries[device.frameRuns - 1].length ==
           address)) {
        entries[device.frameRuns - 1].length += kPageSize;
        continue;
      }

      entries[device.frameRuns++] = {static_cast<uint64_t>(address),
                                     static_cast<uint32_t>(kPageSize), 0};
    }
    attached.entryCount = static_cast<uint32_t>(device.frameRuns);

    auto attachLength = sizeof(desktop::virtiogpu::ResourceAttachBacking) +
                        device.frameRuns * sizeof(desktop::virtiogpu::MemoryEntry);
    if (!co_await commands.send(attachLength, sizeof(desktop::virtiogpu::Header))) {
      co_return false;
    }

    auto &scanout = commands.as<desktop::virtiogpu::SetScanout>(desktop::virtiogpu::kCmdSetScanout);
    scanout.rect = {0, 0, kWidth, kHeight};
    scanout.scanoutId = kScanoutId;
    scanout.resourceId = kResourceId;

    if (!co_await commands.send(sizeof(scanout), sizeof(desktop::virtiogpu::Header))) {
      co_return false;
    }

    co_return true;
  }

  // What the device says it has. Asked rather than assumed, because a scanout this driver is about
  // to point at has to be one the device has -- and because a device with none is one that would
  // take every command here and show nothing.
  desktop::base::Async<bool> readDisplayInfo(Commands &commands, BoundDevice &device) {
    auto scanouts = device.transport->readConfiguration(
        offsetof(desktop::virtiogpu::Configuration, scanoutCount));
    if (!scanouts) {
      desktop::base::logError("%s has no scanout to show a picture on.", device.name.c_str());
      co_return false;
    }

    commands.bare(desktop::virtiogpu::kCmdGetDisplayInfo);

    if (!co_await commands.send(sizeof(desktop::virtiogpu::Header),
                                sizeof(desktop::virtiogpu::DisplayInfo))) {
      co_return false;
    }

    const auto &info =
        *reinterpret_cast<const desktop::virtiogpu::DisplayInfo *>(commands.answer());
    const auto &first = info.displays[kScanoutId];

    desktop::base::logDebug("%s scanout %u is %ux%u and is %s.", device.name.c_str(), kScanoutId,
                            first.rect.width, first.rect.height,
                            first.enabled ? "enabled" : "disabled");

    // A mode larger than the device will show is a picture nobody sees. QEMU's virtio-gpu accepts a
    // resource smaller than its window and resizes to it, so this is the bound that matters.
    if (first.rect.width && ((first.rect.width < kWidth) || (first.rect.height < kHeight))) {
      desktop::base::logError("%s is %ux%u, which is smaller than the %ux%u this shows.",
                              device.name.c_str(), first.rect.width, first.rect.height, kWidth,
                              kHeight);
      co_return false;
    }

    co_return true;
  }

  desktop::base::Executor &executor_;
  std::vector<std::unique_ptr<BoundDevice>> devices_;
  std::vector<std::unique_ptr<DeviceServer>> servers_;
};

// What the Loader says to this process when the Device Manager opened the name it declared.
class ProviderImplementation : public desktop::rpc::Provider::Service {
public:
  ProviderImplementation(desktop::base::Executor &executor, VirtioGpu &driver)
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
  VirtioGpu &driver_;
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

  VirtioGpu driver(executor);
  ProviderImplementation answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, provider, answering);
  server.start();

  executor.run();

  desktop::base::logError("The loop ended, which it should not have.");
  return 1;
}

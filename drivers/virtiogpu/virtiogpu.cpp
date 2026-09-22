/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Virtio GPU driver
 *   Desktop Drivers
 **********************************************************/
#include "protocol.h"
#include <virtio/pci.h>
#include <virtio/queue.h>
#include <virtio/transport.h>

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
#include <gpu.capnp.h>
#include <gpu.rpc.h>
#include <limits>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <string_view>
#include <vector>

// A display, which on both machines is the same virtio device on a different bus -- virtio-gpu-pci
// on the PC and virtio-gpu-device on the virt board, exactly as the block and entropy drivers span
// the two. It always serves <drivers/display.capnp>'s CPU framebuffer. A PCI function with the
// complete Venus feature set also serves <drivers/gpu.capnp> without changing that fallback.
namespace {

constexpr size_t kPageSize = 0x1000;

// The control queue, which is the only one this uses. The cursor queue is queue one and needs a
// cursor to put on it.
constexpr uint16_t kControlQueue = 0;

// Bounded well below what any device offers. One command is outstanding at a time here -- every one
// of them is a round trip the caller waits for -- so the ring exists to be a ring.
constexpr uint16_t kQueueSize = 8;

// Allocate the framebuffer once at the maximum supported mode. Resizes reuse it
// because clients may retain mapped frame handles. Scattered pages avoid the
// physical allocator's 4 MiB contiguous-allocation limit.
constexpr uint32_t kMaxWidth = 3840;
constexpr uint32_t kMaxHeight = 2160;
constexpr uint32_t kBytesPerPixel = 4;
constexpr size_t kFrameSize = static_cast<size_t>(kMaxWidth) * kMaxHeight * kBytesPerPixel;
constexpr size_t kFramePages = (kFrameSize + kPageSize - 1) / kPageSize;

// What to show when the device says nothing is enabled, which is not the same as a device that is
// showing something small: the mode is what everything above this is laid out against, and it
// cannot be nothing.
constexpr uint32_t kFallbackWidth = 1024;
constexpr uint32_t kFallbackHeight = 768;

// And the smallest mode this will pass on. A console divides the mode by its font cell, so a
// window dragged down to nothing would otherwise become a screen of no rows.
constexpr uint32_t kMinWidth = 320;
constexpr uint32_t kMinHeight = 200;
constexpr unsigned kFeatureBlobAlignment = 5;

// A virtio-gpu 2D resource has no stride: it is tightly packed, and a transfer's offset is an
// offset into that packing. So the mode is a prefix of the framebuffer rather than a sub-rectangle
// of it, and how far apart its rows are is not a free choice.
constexpr uint32_t strideFor(uint32_t width) { return width * kBytesPerPixel; }

// Where in the DMA pool the rings stop and the command buffers begin. Most commands fit in their
// header, but attach-backing carries one entry per physical run. Reserving for the worst case --
// every framebuffer page separate -- keeps fragmentation from changing whether the command fits.
constexpr size_t kAttachCommandSize = sizeof(desktop::virtiogpu::ResourceAttachBacking) +
                                      kFramePages * sizeof(desktop::virtiogpu::MemoryEntry);
constexpr size_t kRequestOffset = kPageSize;
constexpr size_t kRequestExtent = (kAttachCommandSize + kPageSize - 1) & ~(kPageSize - 1);
constexpr size_t kResponseOffset = kRequestOffset + kRequestExtent;
constexpr size_t kResponseExtent = 16 * kPageSize;

static_assert(kFrameSize % kPageSize == 0);

// The two resources this alternates between. A resize creates the one the scanout is not pointed
// at, shows it, and only then drops the old one, so the screen is never pointed at nothing.
// Resource zero is reserved by the protocol to mean exactly that, and is what a device with no
// picture yet has.
constexpr uint32_t kNoResource = 0;
constexpr uint32_t kFirstResourceId = 1;
constexpr uint32_t kSecondResourceId = 2;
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
  // runs. It is minted here against the scatter-memory right the manifest declares. The runs are
  // kept rather than rebuilt, because a resize attaches this same memory to a new resource.
  desktop::base::Pageset frame;
  desktop::base::Vmar frameMapping;
  uint8_t *pixels = nullptr;
  std::vector<desktop::virtiogpu::MemoryEntry> runs;

  // What the device is showing, and how many times it has been changed. A caller passes the
  // generation it last saw back to watch(), which is what makes a change impossible to miss.
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t stride = 0;
  uint32_t generation = 0;
  uint32_t resourceId = kNoResource;

  // Present only when the PCI function negotiated the complete Venus transport. The aperture is
  // never mapped wholesale: each blob receives a bounded pageset for its allocated subrange.
  bool accelerated = false;
  uint64_t negotiatedFeatures = 0;
  uintptr_t apertureAddress = 0;
  uint64_t apertureSize = 0;
  uint32_t blobAlignment = kPageSize;
  uint32_t capsetVersion = 0;
  std::vector<uint8_t> venusCapset;
  uint32_t nextContextId = 1;
  uint32_t nextResourceId = 3;

  struct ApertureRange {
    uint64_t offset;
    uint64_t size;
  };
  std::vector<ApertureRange> apertureFree;

  // The one request buffer, and whoever has it. Every command in this driver is built in the same
  // memory, so a flush and a resize take turns; idleWrite says it has been let go.
  bool busy = false;
  desktop::base::Channel idleRead;
  desktop::base::Channel idleWrite;

  // What the pump has to say. A command the device finished, and a configuration change it raised
  // -- a flag for what happened and a channel to wake whoever is waiting for it, which is what this
  // tree uses in place of a condition variable. See drivers/virtiokeyboard/virtiokeyboard.cpp.
  bool completed = false;
  uint32_t completedBytes = 0;
  desktop::base::Channel doneRead;
  desktop::base::Channel doneWrite;
  bool changed = false;
  desktop::base::Channel changeRead;
  desktop::base::Channel changeWrite;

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

// A zero-byte message to whoever is waiting on the other end. A full channel is not a failure: the
// signal is a transition and one already queued says the same thing this one would.
void signal(BoundDevice &device, desktop::base::Channel &end, const char *what) {
  auto status = desktop::base::channelWrite(end.handle(), nullptr, 0, nullptr, 0);
  if ((status != desktop::SystemCallError::kSuccess) &&
      (status != desktop::SystemCallError::kNotReady)) {
    desktop::base::logWarning("%s could not signal %s: %ld.", device.name.c_str(), what,
                              static_cast<long>(status));
  }
}

// Takes back every signal on a channel, because what is being waited on is a flag and these are
// only the wake-ups for it. A signal left behind is the next wait returning at once.
void drain(desktop::base::Channel &end) {
  for (;;) {
    size_t bytes = 0;
    size_t handles = 0;
    if (desktop::base::channelRead(end.handle(), nullptr, &bytes, nullptr, &handles) !=
        desktop::SystemCallError::kSuccess) {
      return;
    }
  }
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

    // Both before the descriptor is offered, which is the one moment nothing is outstanding: any
    // flag or signal found here is the last command's and cannot be this one's.
    device_.completed = false;
    device_.completedBytes = 0;
    drain(device_.doneRead);

    uint16_t head = 0;
    if (!device_.queue.offer(buffers, 2, head)) {
      co_return false;
    }

    device_.transport->notify(kControlQueue);

    // The interrupt belongs to pump(), not to this. A configuration change shares the line with a
    // finished command, and a wait here would be a resize acknowledged and thrown away in order to
    // find out that a flush had completed.
    while (!device_.completed) {
      auto status = co_await desktop::base::Awaitable(executor_, device_.doneRead.handle());
      if (status != desktop::SystemCallError::kSuccess) {
        co_return false;
      }

      drain(device_.doneRead);
    }

    device_.completed = false;

    if (device_.completedBytes < expected) {
      desktop::base::logError("%s returned a %u-byte answer where %llu were required.",
                              device_.name.c_str(), device_.completedBytes,
                              static_cast<unsigned long long>(expected));
      co_return false;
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

namespace {

// The one thing that waits on the interrupt.
//
// A virtio device raises one line for two unrelated things: a buffer it has finished with, and a
// configuration space that now reads differently. Whoever waits on that line has to be prepared for
// either, so it cannot be the coroutine that sent a command -- it would acknowledge a resize in
// order to discover that the resize was not what it was waiting for, and the resize would be gone.
desktop::base::Task pump(desktop::base::Executor &executor, BoundDevice &device) {
  for (;;) {
    auto status = co_await desktop::base::Awaitable(executor, device.interrupt.handle());
    if (status != desktop::SystemCallError::kSuccess) {
      desktop::base::logError("Waiting for %s's interrupt failed with %ld.", device.name.c_str(),
                              static_cast<long>(status));
      co_return;
    }

    // The device is told first and the kernel second. The device goes on asserting the line until
    // its interrupt status is acknowledged, so acknowledging the object first would unmask a line
    // that is still raised and arrive straight back here.
    auto raised = device.transport->interruptStatus();
    if (raised) {
      device.transport->acknowledgeInterrupt(raised);
    }

    device.interrupt.acknowledge();

    // Whatever the queue holds, whatever the status said. Only one command is ever outstanding, so
    // this takes at most one -- but taking is what makes the descriptor available again, and a ring
    // read only when a bit was set is a ring that fills up over a status this driver misread.
    uint16_t descriptor = 0;
    uint32_t written = 0;
    auto finished = false;
    while (device.queue.take(descriptor, written)) {
      finished = true;
      device.completedBytes = written;
    }

    if (finished) {
      device.completed = true;
      signal(device, device.doneWrite, "a finished command");
    }

    if (!(raised & desktop::virtio::Transport::kInterruptConfigurationChanged)) {
      continue;
    }

    // What the device says changed, and telling it that it has been seen. Cleared here rather than
    // where it is acted on, because the bits are the device's record of what it raised: leaving
    // them set is the same event arriving again.
    auto events = device.transport->readConfiguration(
        offsetof(desktop::virtiogpu::Configuration, eventsRead));
    if (!events) {
      continue;
    }

    device.transport->writeConfiguration(offsetof(desktop::virtiogpu::Configuration, eventsClear),
                                         events);

    if (events & desktop::virtiogpu::kEventDisplay) {
      device.changed = true;
      signal(device, device.changeWrite, "a display change");
    }
  }
}

// Takes the request buffer, waiting for whoever has it.
//
// One waiter at a time by design: a flush that finds the buffer taken refuses rather than queues,
// so the only coroutine that ever waits here is the one handling a resize. A second waiter would
// need the signal to be counted rather than drained.
desktop::base::Async<bool> acquire(desktop::base::Executor &executor, BoundDevice &device) {
  while (device.busy) {
    auto status = co_await desktop::base::Awaitable(executor, device.idleRead.handle());
    if (status != desktop::SystemCallError::kSuccess) {
      co_return false;
    }

    drain(device.idleRead);
  }

  device.busy = true;
  co_return true;
}

void release(BoundDevice &device) {
  device.busy = false;
  signal(device, device.idleWrite, "an idle device");
}

uint64_t allocateAperture(BoundDevice &device, uint64_t size) {
  auto alignment = static_cast<uint64_t>(device.blobAlignment);
  if (alignment < kPageSize) {
    alignment = kPageSize;
  }

  if (!size || size > std::numeric_limits<uint64_t>::max() - (alignment - 1)) {
    return std::numeric_limits<uint64_t>::max();
  }
  size = (size + alignment - 1) / alignment * alignment;

  for (size_t index = 0; index < device.apertureFree.size(); ++index) {
    auto range = device.apertureFree[index];
    auto start = (range.offset + alignment - 1) / alignment * alignment;
    if ((start < range.offset) || (start - range.offset > range.size) ||
        (size > range.size - (start - range.offset))) {
      continue;
    }

    auto before = start - range.offset;
    auto after = range.size - before - size;
    device.apertureFree.erase(device.apertureFree.begin() + static_cast<ptrdiff_t>(index));
    if (after) {
      device.apertureFree.insert(device.apertureFree.begin() + static_cast<ptrdiff_t>(index),
                                 {start + size, after});
    }
    if (before) {
      device.apertureFree.insert(device.apertureFree.begin() + static_cast<ptrdiff_t>(index),
                                 {range.offset, before});
    }
    return start;
  }

  return std::numeric_limits<uint64_t>::max();
}

void releaseAperture(BoundDevice &device, uint64_t offset, uint64_t size) {
  auto alignment = static_cast<uint64_t>(device.blobAlignment);
  if (alignment < kPageSize) {
    alignment = kPageSize;
  }
  size = (size + alignment - 1) / alignment * alignment;

  auto position = device.apertureFree.begin();
  while ((position != device.apertureFree.end()) && (position->offset < offset)) {
    ++position;
  }
  position = device.apertureFree.insert(position, {offset, size});

  if ((position != device.apertureFree.begin()) &&
      ((position - 1)->offset + (position - 1)->size == position->offset)) {
    --position;
    position->size += (position + 1)->size;
    device.apertureFree.erase(position + 1);
  }
  if ((position + 1 != device.apertureFree.end()) &&
      (position->offset + position->size == (position + 1)->offset)) {
    position->size += (position + 1)->size;
    device.apertureFree.erase(position + 1);
  }
}

desktop::MemoryCache cacheFor(uint32_t mapInfo) {
  switch (mapInfo & desktop::virtiogpu::kMapCacheMask) {
  case desktop::virtiogpu::kMapCacheCached:
    return desktop::MemoryCache::kWriteBack;
  case desktop::virtiogpu::kMapCacheUncached:
    return desktop::MemoryCache::kStrongUncacheable;
  case desktop::virtiogpu::kMapCacheWriteCombining:
    return desktop::MemoryCache::kWriteCombining;
  default:
    throw desktop::InvalidParameterException();
  }
}

// What the device says it has.
//
// Zero for a device that reports its scanout disabled, which is not the same as a small one: a
// window that has gone away should leave the mode where it was rather than resize the screen to a
// guess. What it does report is clamped at both ends, because the ceiling is the memory there is
// and the floor is a screen that still holds characters.
desktop::base::Async<bool> readDisplayInfo(Commands &commands, BoundDevice &device, uint32_t &width,
                                           uint32_t &height) {
  commands.bare(desktop::virtiogpu::kCmdGetDisplayInfo);

  if (!co_await commands.send(sizeof(desktop::virtiogpu::Header),
                              sizeof(desktop::virtiogpu::DisplayInfo))) {
    co_return false;
  }

  const auto &info = *reinterpret_cast<const desktop::virtiogpu::DisplayInfo *>(commands.answer());
  const auto &first = info.displays[kScanoutId];

  width = first.enabled ? first.rect.width : 0;
  height = first.enabled ? first.rect.height : 0;

  desktop::base::logDebug("%s scanout %u is %ux%u and is %s.", device.name.c_str(), kScanoutId,
                          first.rect.width, first.rect.height,
                          first.enabled ? "enabled" : "disabled");

  if (width && height) {
    width = (width > kMaxWidth) ? kMaxWidth : ((width < kMinWidth) ? kMinWidth : width);
    height = (height > kMaxHeight) ? kMaxHeight : ((height < kMinHeight) ? kMinHeight : height);
  } else {
    width = 0;
    height = 0;
  }

  co_return true;
}

// The framebuffer, described to the device as the runs of physical pages it is.
//
// The whole of it every time, even for a resource that covers only the front of it. A resource is
// tightly packed and the device reads no further than its width times its height, so backing it
// with more memory than it needs costs a longer command and nothing else -- and it means a resize
// hands over exactly what the first attach did.
desktop::base::Async<bool> attachBacking(Commands &commands, BoundDevice &device,
                                         uint32_t resourceId) {
  auto &attached = commands.as<desktop::virtiogpu::ResourceAttachBacking>(
      desktop::virtiogpu::kCmdResourceAttachBacking);
  attached.resourceId = resourceId;
  attached.entryCount = static_cast<uint32_t>(device.runs.size());

  auto *entries = reinterpret_cast<desktop::virtiogpu::MemoryEntry *>(&attached + 1);
  for (size_t index = 0; index < device.runs.size(); ++index) {
    entries[index] = device.runs[index];
  }

  co_return co_await commands.send(sizeof(desktop::virtiogpu::ResourceAttachBacking) +
                                       device.runs.size() * sizeof(desktop::virtiogpu::MemoryEntry),
                                   sizeof(desktop::virtiogpu::Header));
}

// Points the scanout at a resource of the given size over the framebuffer that is already there.
//
// The other resource identifier and not the current one: created, backed and shown before the old
// one is dropped, so there is no moment when the scanout names nothing.
desktop::base::Async<bool> reshape(Commands &commands, BoundDevice &device, uint32_t width,
                                   uint32_t height) {
  auto wanted = (device.resourceId == kFirstResourceId) ? kSecondResourceId : kFirstResourceId;

  auto &created =
      commands.as<desktop::virtiogpu::ResourceCreate2d>(desktop::virtiogpu::kCmdResourceCreate2d);
  created.resourceId = wanted;
  created.format = desktop::virtiogpu::kFormatB8G8R8X8;
  created.width = width;
  created.height = height;

  if (!co_await commands.send(sizeof(created), sizeof(desktop::virtiogpu::Header))) {
    co_return false;
  }

  if (!co_await attachBacking(commands, device, wanted)) {
    co_return false;
  }

  auto &scanout = commands.as<desktop::virtiogpu::SetScanout>(desktop::virtiogpu::kCmdSetScanout);
  scanout.rect = {0, 0, width, height};
  scanout.scanoutId = kScanoutId;
  scanout.resourceId = wanted;

  if (!co_await commands.send(sizeof(scanout), sizeof(desktop::virtiogpu::Header))) {
    co_return false;
  }

  // Reported by send() and not fatal here. The screen is already showing the new resource, so a
  // device that will not let go of the old one is memory left behind rather than a broken picture.
  if (device.resourceId != kNoResource) {
    auto &dropped =
        commands.as<desktop::virtiogpu::ResourceUnref>(desktop::virtiogpu::kCmdResourceUnref);
    dropped.resourceId = device.resourceId;
    (void)co_await commands.send(sizeof(dropped), sizeof(desktop::virtiogpu::Header));
  }

  device.resourceId = wanted;
  device.width = width;
  device.height = height;
  device.stride = strideFor(width);
  ++device.generation;
  co_return true;
}

desktop::base::Async<bool> discoverVenus(desktop::base::Executor &executor, BoundDevice &device) {
  Commands commands(executor, device);
  auto count =
      device.transport->readConfiguration(offsetof(desktop::virtiogpu::Configuration, capsetCount));

  for (uint32_t index = 0; index < count; ++index) {
    auto &query =
        commands.as<desktop::virtiogpu::GetCapsetInfo>(desktop::virtiogpu::kCmdGetCapsetInfo);
    query.index = index;

    if (!co_await commands.send(sizeof(query), sizeof(desktop::virtiogpu::CapsetInfo))) {
      co_return false;
    }

    const auto &info = *reinterpret_cast<const desktop::virtiogpu::CapsetInfo *>(commands.answer());
    if ((info.header.type != desktop::virtiogpu::kRespOkCapsetInfo) ||
        (info.id != desktop::virtiogpu::kCapsetVenus)) {
      continue;
    }

    if (!info.maximumSize ||
        (info.maximumSize > kResponseExtent - sizeof(desktop::virtiogpu::Header))) {
      desktop::base::logWarning("%s's Venus capset is an unsupported size (%u bytes).",
                                device.name.c_str(), info.maximumSize);
      co_return false;
    }

    auto &get = commands.as<desktop::virtiogpu::GetCapset>(desktop::virtiogpu::kCmdGetCapset);
    get.id = info.id;
    get.version = info.maximumVersion;
    auto responseSize = sizeof(desktop::virtiogpu::Header) + info.maximumSize;
    if (!co_await commands.send(sizeof(get), responseSize)) {
      co_return false;
    }

    const auto &capset = *reinterpret_cast<const desktop::virtiogpu::Capset *>(commands.answer());
    if (capset.header.type != desktop::virtiogpu::kRespOkCapset) {
      co_return false;
    }

    device.capsetVersion = info.maximumVersion;
    device.venusCapset.assign(capset.data, capset.data + info.maximumSize);
    device.blobAlignment = (device.negotiatedFeatures & (uint64_t{1} << kFeatureBlobAlignment))
                               ? device.transport->readConfiguration(
                                     offsetof(desktop::virtiogpu::Configuration, blobAlignment))
                               : kPageSize;
    if (!device.blobAlignment)
      device.blobAlignment = kPageSize;
#if defined(__aarch64__)
    // Apple Silicon's HVF memory slots use the host's 16 KiB page size. A smaller
    // blob can make QEMU submit a slot that HVF cannot represent.
    device.blobAlignment = std::max(device.blobAlignment, uint32_t{4 * kPageSize});
#endif
    if (device.blobAlignment & (device.blobAlignment - 1)) {
      desktop::base::logWarning("%s reports a non-power-of-two blob alignment of %u.",
                                device.name.c_str(), device.blobAlignment);
      co_return false;
    }

    device.apertureFree.push_back({0, device.apertureSize});
    co_return true;
  }

  desktop::base::logInfo("%s has no Venus capset; CPU presentation remains available.",
                         device.name.c_str());
  co_return false;
}
} // namespace

struct GpuContextState {
  uint32_t id = 0;
  uint32_t timelines = 0;
  uint32_t nextSequence = 1;
  uint32_t completedSequence = 0;
  bool closing = false;
  bool closed = false;
};

class GpuResourceService : public desktop::rpc::GpuResource::Service {
public:
  GpuResourceService(desktop::base::Executor &executor, BoundDevice &device,
                     GpuContextState &context, uint32_t id, uint32_t flags, uint64_t blobId,
                     uint64_t size)
      : executor_(executor), device_(device), context_(context), id_(id), flags_(flags),
        blobId_(blobId), size_(size) {}

  desktop::base::rpc::Handled info(InfoContext context) override {
    if (closed_) {
      context.fail(desktop::SystemCallError::kCanceled);
      co_return;
    }
    context.results().setSize(size_);
    context.results().setBlobId(blobId_);
    context.results().setFlags(flags_);
    context.results().setCommandId(id_);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled map(MapContext context) override {
    if (closed_ || context_.closing) {
      context.fail(desktop::SystemCallError::kCanceled);
      co_return;
    }
    if (!(flags_ & desktop::virtiogpu::kBlobFlagMappable)) {
      context.fail(desktop::SystemCallError::kAccess);
      co_return;
    }

    if (!mapped_) {
      auto offset = allocateAperture(device_, size_);
      if (offset == std::numeric_limits<uint64_t>::max()) {
        context.fail(desktop::SystemCallError::kNoMemory);
        co_return;
      }

      if (!co_await acquire(executor_, device_)) {
        releaseAperture(device_, offset, size_);
        context.fail(desktop::SystemCallError::kCanceled);
        co_return;
      }

      Commands commands(executor_, device_);
      auto &command =
          commands.as<desktop::virtiogpu::ResourceMapBlob>(desktop::virtiogpu::kCmdResourceMapBlob);
      command.header.contextId = context_.id;
      command.resourceId = id_;
      command.offset = offset;
      auto mapped = co_await commands.send(sizeof(command), sizeof(desktop::virtiogpu::MapInfo));

      desktop::MemoryCache cache = desktop::MemoryCache::kStrongUncacheable;
      if (mapped) {
        const auto &answer =
            *reinterpret_cast<const desktop::virtiogpu::MapInfo *>(commands.answer());
        mapped = answer.header.type == desktop::virtiogpu::kRespOkMapInfo;
        if (mapped) {
          try {
            cache = cacheFor(answer.mapInfo);
          } catch (const std::exception &) {
            mapped = false;
          }
        }
      }
      release(device_);

      if (!mapped) {
        // The host may have accepted the mapping and returned unusable metadata. Keep its range
        // quarantined: only a successful UNMAP makes it safe to allocate again.
        context.fail(desktop::SystemCallError::kUnexpected);
        co_return;
      }

      mapped_ = true;
      mappedOffset_ = offset;
      cache_ = cache;
      try {
        mappedView_ = desktop::base::PagesetRef::createPhysicalView(
            desktop::base::systemHandle(), device_.apertureAddress + offset,
            static_cast<size_t>(size_), cache_);
      } catch (const std::exception &thrown) {
        desktop::base::logError("Could not expose GPU resource %u: %s.", id_, thrown.what());
        scheduleClose();
        context.fail(desktop::SystemCallError::kNoMemory);
        co_return;
      }
    }

    try {
      auto shared = mappedView_.duplicate(
          desktop::PagesetRights::kDuplicate | desktop::PagesetRights::kTransfer |
          desktop::PagesetRights::kObserve | desktop::PagesetRights::kRead |
          desktop::PagesetRights::kWrite);
      context.handles.pages = shared.release();
      context.results().setSize(size_);
      context.results().setCache(static_cast<uint32_t>(cache_));
      context.reply();
    } catch (const std::exception &) {
      context.fail(desktop::SystemCallError::kNoMemory);
    }
    co_return;
  }

  desktop::base::rpc::Handled unmap(UnmapContext context) override {
    if (closed_ || context_.closing) {
      context.fail(desktop::SystemCallError::kCanceled);
      co_return;
    }
    if (!(co_await unmapResource())) {
      context.fail(desktop::SystemCallError::kUnexpected);
      co_return;
    }
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled present(PresentContext context) override {
    if (closed_ || context_.closing) {
      context.fail(desktop::SystemCallError::kCanceled);
      co_return;
    }

    auto width = context.params().getWidth();
    auto height = context.params().getHeight();
    auto stride = context.params().getStride();
    auto offset = context.params().getOffset();
    if (!width || !height || (stride < width * kBytesPerPixel) || (offset > size_) ||
        (static_cast<uint64_t>(stride) * height > size_ - offset)) {
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }

    auto sequence = nextCompletion(context);
    if (!sequence) {
      co_return;
    }
    if (!co_await acquire(executor_, device_)) {
      context.fail(desktop::SystemCallError::kCanceled);
      co_return;
    }

    Commands commands(executor_, device_);
    auto &command =
        commands.as<desktop::virtiogpu::SetScanoutBlob>(desktop::virtiogpu::kCmdSetScanoutBlob);
    command.header.flags = desktop::virtiogpu::kFlagFence;
    command.header.fenceId = token(sequence);
    command.header.contextId = context_.id;
    command.rect = {0, 0, width, height};
    command.scanoutId = kScanoutId;
    command.resourceId = id_;
    command.width = width;
    command.height = height;
    command.format = context.params().getFormat();
    command.strides[0] = stride;
    command.offsets[0] = offset;

    auto shown = co_await commands.send(sizeof(command), sizeof(desktop::virtiogpu::Header));
    if (shown) {
      const auto &answer = *reinterpret_cast<const desktop::virtiogpu::Header *>(commands.answer());
      shown =
          (answer.flags & desktop::virtiogpu::kFlagFence) && (answer.fenceId == token(sequence));
    }
    release(device_);
    if (!shown) {
      context.fail(desktop::SystemCallError::kUnexpected);
      co_return;
    }

    context_.completedSequence = sequence;
    context.results().setCompletion(token(sequence));
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled destroy(DestroyContext context) override {
    if (!(co_await close())) {
      context.fail(desktop::SystemCallError::kUnexpected);
      co_return;
    }
    context.reply();
    co_return;
  }

  void scheduleClose() {
    if (!closing_ && !closed_) {
      executor_.spawn(closeDetached());
    }
  }

  desktop::base::Async<bool> close() {
    if (closed_) {
      co_return true;
    }
    if (closing_) {
      co_return false;
    }
    closing_ = true;

    auto okay = co_await unmapResource();
    if (co_await acquire(executor_, device_)) {
      Commands commands(executor_, device_);
      auto &detached = commands.as<desktop::virtiogpu::ContextResource>(
          desktop::virtiogpu::kCmdContextDetachResource);
      detached.header.contextId = context_.id;
      detached.resourceId = id_;
      okay = (co_await commands.send(sizeof(detached), sizeof(desktop::virtiogpu::Header))) && okay;

      auto &released =
          commands.as<desktop::virtiogpu::ResourceUnref>(desktop::virtiogpu::kCmdResourceUnref);
      released.resourceId = id_;
      okay = (co_await commands.send(sizeof(released), sizeof(desktop::virtiogpu::Header))) && okay;
      release(device_);
    } else {
      okay = false;
    }

    closed_ = true;
    closing_ = false;
    co_return okay;
  }

private:
  uint64_t token(uint32_t sequence) const {
    return (static_cast<uint64_t>(context_.id) << 32) | sequence;
  }

  template <typename Context> uint32_t nextCompletion(Context &context) {
    auto sequence = context_.nextSequence++;
    if (!sequence) {
      context.fail(desktop::SystemCallError::kOutOfBounds);
      return 0;
    }
    return sequence;
  }

  desktop::base::Async<bool> unmapResource() {
    if (!mapped_) {
      co_return true;
    }

    // Revocation is synchronous and precedes the device command. Even if UNMAP fails, no process
    // can retain access and the range remains quarantined instead of being assigned again.
    if (mappedView_.valid()) {
      mappedView_.revoke();
    }
    mappedView_ = {};

    if (!co_await acquire(executor_, device_)) {
      mapped_ = false;
      co_return false;
    }
    Commands commands(executor_, device_);
    auto &command = commands.as<desktop::virtiogpu::ResourceUnmapBlob>(
        desktop::virtiogpu::kCmdResourceUnmapBlob);
    command.header.contextId = context_.id;
    command.resourceId = id_;
    auto unmapped = co_await commands.send(sizeof(command), sizeof(desktop::virtiogpu::Header));
    release(device_);

    if (unmapped) {
      releaseAperture(device_, mappedOffset_, size_);
    }
    mapped_ = false;
    co_return unmapped;
  }

  desktop::base::Task closeDetached() { (void)co_await close(); }

  desktop::base::Executor &executor_;
  BoundDevice &device_;
  GpuContextState &context_;
  uint32_t id_;
  uint32_t flags_;
  uint64_t blobId_;
  uint64_t size_;
  bool mapped_ = false;
  uint64_t mappedOffset_ = 0;
  desktop::MemoryCache cache_ = desktop::MemoryCache::kStrongUncacheable;
  desktop::base::Pageset mappedView_;
  bool closing_ = false;
  bool closed_ = false;
};

class GpuContextService : public desktop::rpc::GpuContext::Service {
public:
  GpuContextService(desktop::base::Executor &executor, BoundDevice &device, uint32_t id,
                    uint32_t timelines)
      : executor_(executor), device_(device), state_{id, timelines} {}

  desktop::base::rpc::Handled createBlob(CreateBlobContext context) override {
    if (state_.closing || state_.closed) {
      context.fail(desktop::SystemCallError::kCanceled);
      co_return;
    }

    auto memory = context.params().getMemory();
    auto flags = context.params().getFlags();
    auto size = context.params().getSize();
    constexpr uint32_t kKnownFlags = desktop::virtiogpu::kBlobFlagMappable |
                                     desktop::virtiogpu::kBlobFlagShareable |
                                     desktop::virtiogpu::kBlobFlagCrossDevice;
    if ((memory != desktop::virtiogpu::kBlobMemoryHost3d) || !size ||
        (size & (device_.blobAlignment - 1)) || (flags & ~kKnownFlags) ||
        ((flags & desktop::virtiogpu::kBlobFlagMappable) && (size > device_.apertureSize))) {
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }

    auto pair = desktop::base::Channel::create();
    auto id = device_.nextResourceId++;
    if (!id) {
      context.fail(desktop::SystemCallError::kOutOfBounds);
      co_return;
    }

    if (!co_await acquire(executor_, device_)) {
      context.fail(desktop::SystemCallError::kCanceled);
      co_return;
    }
    Commands commands(executor_, device_);
    auto &created = commands.as<desktop::virtiogpu::ResourceCreateBlob>(
        desktop::virtiogpu::kCmdResourceCreateBlob);
    created.header.contextId = state_.id;
    created.resourceId = id;
    created.memory = memory;
    created.flags = flags;
    created.blobId = context.params().getBlobId();
    created.size = size;
    auto okay = co_await commands.send(sizeof(created), sizeof(desktop::virtiogpu::Header));

    if (okay) {
      auto &attached = commands.as<desktop::virtiogpu::ContextResource>(
          desktop::virtiogpu::kCmdContextAttachResource);
      attached.header.contextId = state_.id;
      attached.resourceId = id;
      okay = co_await commands.send(sizeof(attached), sizeof(desktop::virtiogpu::Header));
    }
    release(device_);

    if (!okay) {
      context.fail(desktop::SystemCallError::kUnexpected);
      co_return;
    }

    auto resource = std::make_unique<GpuResourceService>(executor_, device_, state_, id, flags,
                                                         context.params().getBlobId(), size);
    auto server = std::make_unique<desktop::rpc::GpuResource::Server>(
        executor_, pair.first.handle(), *resource);
    server->onEnded(
        [](void *opaque) { static_cast<GpuResourceService *>(opaque)->scheduleClose(); },
        resource.get());
    server->start();
    (void)pair.first.release();
    resources_.push_back({std::move(resource), std::move(server)});

    context.handles.resource = pair.second.release();
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled submit(SubmitContext context) override {
    if (state_.closing || state_.closed) {
      context.fail(desktop::SystemCallError::kCanceled);
      co_return;
    }

    auto timeline = context.params().getTimeline();
    auto data = context.params().getCommand();
    if ((timeline >= state_.timelines) || !data.size() ||
        (data.size() > kRequestExtent - sizeof(desktop::virtiogpu::Submit3d))) {
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }

    for (auto dependency : context.params().getDependencies()) {
      if ((dependency >> 32 != state_.id) ||
          (static_cast<uint32_t>(dependency) > state_.completedSequence)) {
        context.fail(desktop::SystemCallError::kNotReady);
        co_return;
      }
    }

    auto sequence = state_.nextSequence++;
    if (!sequence) {
      context.fail(desktop::SystemCallError::kOutOfBounds);
      co_return;
    }
    auto completion = (static_cast<uint64_t>(state_.id) << 32) | sequence;

    if (!co_await acquire(executor_, device_)) {
      context.fail(desktop::SystemCallError::kCanceled);
      co_return;
    }
    Commands commands(executor_, device_);
    auto &submitted = commands.as<desktop::virtiogpu::Submit3d>(desktop::virtiogpu::kCmdSubmit3d);
    submitted.header.flags = desktop::virtiogpu::kFlagFence | desktop::virtiogpu::kFlagRingIndex;
    submitted.header.fenceId = completion;
    submitted.header.contextId = state_.id;
    submitted.header.ringIndex = timeline;
    submitted.size = static_cast<uint32_t>(data.size());
    __builtin_memcpy(&submitted + 1, data.begin(), data.size());

    auto okay =
        co_await commands.send(sizeof(submitted) + data.size(), sizeof(desktop::virtiogpu::Header));
    if (okay) {
      const auto &answer = *reinterpret_cast<const desktop::virtiogpu::Header *>(commands.answer());
      okay = (answer.flags & desktop::virtiogpu::kFlagFence) && (answer.fenceId == completion);
    }
    release(device_);
    if (!okay) {
      context.fail(desktop::SystemCallError::kUnexpected);
      co_return;
    }

    state_.completedSequence = sequence;
    context.results().setCompletion(completion);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled destroy(DestroyContext context) override {
    if (!(co_await close())) {
      context.fail(desktop::SystemCallError::kUnexpected);
      co_return;
    }
    context.reply();
    co_return;
  }

  void scheduleClose() {
    if (!state_.closing && !state_.closed) {
      executor_.spawn(closeDetached());
    }
  }

  desktop::base::Async<bool> close() {
    if (state_.closed) {
      co_return true;
    }
    if (state_.closing) {
      co_return false;
    }
    state_.closing = true;

    auto okay = true;
    for (auto &resource : resources_) {
      okay = (co_await resource.service->close()) && okay;
    }

    if (co_await acquire(executor_, device_)) {
      Commands commands(executor_, device_);
      auto &destroyed =
          commands.as<desktop::virtiogpu::ContextDestroy>(desktop::virtiogpu::kCmdContextDestroy);
      destroyed.header.contextId = state_.id;
      okay =
          (co_await commands.send(sizeof(destroyed), sizeof(desktop::virtiogpu::Header))) && okay;
      release(device_);
    } else {
      okay = false;
    }

    state_.closed = true;
    state_.closing = false;
    co_return okay;
  }

private:
  desktop::base::Task closeDetached() { (void)co_await close(); }

  struct ResourceEntry {
    std::unique_ptr<GpuResourceService> service;
    std::unique_ptr<desktop::rpc::GpuResource::Server> server;
  };

  desktop::base::Executor &executor_;
  BoundDevice &device_;
  GpuContextState state_;
  std::vector<ResourceEntry> resources_;
};

class GpuService : public desktop::rpc::Gpu::Service {
public:
  GpuService(desktop::base::Executor &executor, BoundDevice &device)
      : executor_(executor), device_(device) {}

  desktop::base::rpc::Handled capabilities(CapabilitiesContext context) override {
    if (closed_ || !device_.accelerated) {
      context.fail(desktop::SystemCallError::kCanceled);
      co_return;
    }
    context.results().setDevice(device_.name);
    context.results().setCapsetVersion(device_.capsetVersion);
    context.results().setCapset(
        capnp::Data::Reader(device_.venusCapset.data(), device_.venusCapset.size()));
    context.results().setApertureSize(device_.apertureSize);
    context.results().setBlobAlignment(device_.blobAlignment);
    context.results().setMaxTimelines(64);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled createContext(CreateContextContext context) override {
    auto timelines = context.params().getTimelines();
    auto name = context.params().getName();
    if (closed_ || !device_.accelerated) {
      context.fail(desktop::SystemCallError::kCanceled);
      co_return;
    }
    if (!timelines || (timelines > 64) || (name.size() > 63)) {
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }

    auto pair = desktop::base::Channel::create();
    auto id = device_.nextContextId++;
    if (!id) {
      context.fail(desktop::SystemCallError::kOutOfBounds);
      co_return;
    }

    if (!co_await acquire(executor_, device_)) {
      context.fail(desktop::SystemCallError::kCanceled);
      co_return;
    }
    Commands commands(executor_, device_);
    auto &created =
        commands.as<desktop::virtiogpu::ContextCreate>(desktop::virtiogpu::kCmdContextCreate);
    created.header.contextId = id;
    created.nameLength = static_cast<uint32_t>(name.size());
    created.initialization = desktop::virtiogpu::kCapsetVenus;
    __builtin_memcpy(created.name, name.begin(), name.size());
    auto okay = co_await commands.send(sizeof(created), sizeof(desktop::virtiogpu::Header));
    release(device_);

    if (!okay) {
      context.fail(desktop::SystemCallError::kUnexpected);
      co_return;
    }

    auto service = std::make_unique<GpuContextService>(executor_, device_, id, timelines);
    auto server = std::make_unique<desktop::rpc::GpuContext::Server>(executor_, pair.first.handle(),
                                                                     *service);
    server->onEnded([](void *opaque) { static_cast<GpuContextService *>(opaque)->scheduleClose(); },
                    service.get());
    server->start();
    (void)pair.first.release();
    contexts_.push_back({std::move(service), std::move(server)});

    context.handles.context = pair.second.release();
    context.reply();
    co_return;
  }

  void scheduleClose() {
    if (!closing_ && !closed_) {
      executor_.spawn(closeDetached());
    }
  }

private:
  desktop::base::Task closeDetached() {
    closing_ = true;
    for (auto &context : contexts_) {
      (void)co_await context.service->close();
    }
    closed_ = true;
    closing_ = false;
  }

  struct ContextEntry {
    std::unique_ptr<GpuContextService> service;
    std::unique_ptr<desktop::rpc::GpuContext::Server> server;
  };

  desktop::base::Executor &executor_;
  BoundDevice &device_;
  std::vector<ContextEntry> contexts_;
  bool closing_ = false;
  bool closed_ = false;
};

// What a caller gets when it opens a display.
class DisplayService : public desktop::rpc::Display::Service {
public:
  DisplayService(desktop::base::Executor &executor, BoundDevice &device)
      : executor_(executor), device_(device), commands_(executor, device) {}

  desktop::base::rpc::Handled mode(ModeContext context) override {
    context.results().setWidth(device_.width);
    context.results().setHeight(device_.height);
    context.results().setStride(device_.stride);
    context.results().setGeneration(device_.generation);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled watch(WatchContext context) override {
    // A caller that is behind is told at once. The generation and not a subscription, because one
    // display serves every caller through one of these: there is nowhere here to keep what a
    // particular caller has already been told, and a call that hung because of that would be a
    // console that never heard about the size it is already meant to be.
    if (context.params().getSince() != device_.generation) {
      answer(context);
      co_return;
    }

    // Keeping the context is keeping the call pending, exactly as a console keeps a read.
    watchers_.push_back(std::move(context));
    co_return;
  }

  // Said by the resize task once the device is showing the new mode, and after it has let the
  // request buffer go -- so a caller that draws the moment it hears is not a caller whose first
  // flush is refused.
  void changed() {
    auto waiting = std::move(watchers_);
    watchers_.clear();

    for (auto &context : waiting) {
      answer(context);
    }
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
    // One command at a time. Every one of these is a round trip the caller waits for, and the
    // request buffer is one buffer -- so a second flush arriving mid-flight would be writing over
    // the command the device is reading. Taken before the rectangle is clipped, because what it is
    // clipped against is the mode and the mode is what a resize changes.
    if (device_.busy) {
      context.fail(desktop::SystemCallError::kNotReady);
      co_return;
    }

    device_.busy = true;

    // Clipped rather than refused, so that a caller which rounded a rectangle outward does not have
    // to have got the arithmetic exactly right.
    auto x = context.params().getX();
    auto y = context.params().getY();

    if ((x >= device_.width) || (y >= device_.height)) {
      release(device_);
      context.reply();
      co_return;
    }

    auto width = context.params().getWidth();
    auto height = context.params().getHeight();
    width = (width > device_.width - x) ? device_.width - x : width;
    height = (height > device_.height - y) ? device_.height - y : height;

    if (!width || !height) {
      release(device_);
      context.reply();
      co_return;
    }

    // Two commands and not one. The pixels this process wrote are in its own memory, and the
    // device's copy of the resource is somewhere else -- transfer moves the rectangle across, and
    // flush is what puts the resource on the screen. Skipping the first shows the previous frame.
    auto &transfer = commands_.as<desktop::virtiogpu::TransferToHost2d>(
        desktop::virtiogpu::kCmdTransferToHost2d);
    transfer.rect = {x, y, width, height};
    transfer.offset =
        static_cast<uint64_t>(y) * device_.stride + static_cast<uint64_t>(x) * kBytesPerPixel;
    transfer.resourceId = device_.resourceId;

    if (!co_await commands_.send(sizeof(transfer), sizeof(desktop::virtiogpu::Header))) {
      release(device_);
      context.fail(desktop::SystemCallError::kUnexpected);
      co_return;
    }

    auto &shown =
        commands_.as<desktop::virtiogpu::ResourceFlush>(desktop::virtiogpu::kCmdResourceFlush);
    shown.rect = {x, y, width, height};
    shown.resourceId = device_.resourceId;

    if (!co_await commands_.send(sizeof(shown), sizeof(desktop::virtiogpu::Header))) {
      release(device_);
      context.fail(desktop::SystemCallError::kUnexpected);
      co_return;
    }

    release(device_);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled accelerator(AcceleratorContext context) override {
    if (!device_.accelerated) {
      context.fail(desktop::SystemCallError::kNoCall);
      co_return;
    }

    auto pair = desktop::base::Channel::create();
    auto service = std::make_unique<GpuService>(executor_, device_);
    auto server =
        std::make_unique<desktop::rpc::Gpu::Server>(executor_, pair.first.handle(), *service);
    server->onEnded([](void *opaque) { static_cast<GpuService *>(opaque)->scheduleClose(); },
                    service.get());
    server->start();
    (void)pair.first.release();
    gpuCallers_.push_back({std::move(service), std::move(server)});

    context.handles.gpu = pair.second.release();
    context.reply();
    co_return;
  }

private:
  void answer(WatchContext &context) {
    context.results().setWidth(device_.width);
    context.results().setHeight(device_.height);
    context.results().setStride(device_.stride);
    context.results().setGeneration(device_.generation);
    context.reply();
  }

  desktop::base::Executor &executor_;
  BoundDevice &device_;
  Commands commands_;
  std::vector<WatchContext> watchers_;

  struct GpuCaller {
    std::unique_ptr<GpuService> service;
    std::unique_ptr<desktop::rpc::Gpu::Server> server;
  };
  std::vector<GpuCaller> gpuCallers_;
};

namespace {

// Follows the device's idea of how big it is.
//
// A window somebody drags is a stream of these, so the size is read after the wait rather than
// carried by it: what arrives is the news that something changed, and what it changed to is
// whatever the device says when this gets round to asking.
desktop::base::Task resizer(desktop::base::Executor &executor, BoundDevice &device,
                            DisplayService &service) {
  Commands commands(executor, device);

  for (;;) {
    while (!device.changed) {
      auto status = co_await desktop::base::Awaitable(executor, device.changeRead.handle());
      if (status != desktop::SystemCallError::kSuccess) {
        desktop::base::logError("Waiting for %s to change size failed with %ld.",
                                device.name.c_str(), static_cast<long>(status));
        co_return;
      }

      drain(device.changeRead);
    }

    device.changed = false;

    if (!co_await acquire(executor, device)) {
      co_return;
    }

    uint32_t width = 0;
    uint32_t height = 0;
    auto moved = false;

    if (co_await readDisplayInfo(commands, device, width, height) && width &&
        ((width != device.width) || (height != device.height))) {
      moved = co_await reshape(commands, device, width, height);
    }

    // Let go before anybody is told. A console repaints the moment it hears, and a flush that
    // arrived while this still held the request buffer would be refused for no reason.
    release(device);

    if (moved) {
      desktop::base::logInfo("%s is now %ux%u.", device.name.c_str(), width, height);
      service.changed();
    }
  }
}
} // namespace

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

  // The one service behind every caller of this device, which is what the resize task tells.
  DisplayService &display() { return service_; }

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
    desktop::base::Channel transport{desktop::base::ChannelRef(context.paramHandles.transport)};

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
      if (auto shared = device->pci.sharedMemory(desktop::virtiogpu::kSharedMemoryHostVisible)) {
        auto regions = description.getRegisters();
        auto index = static_cast<unsigned>(1 + shared->bar);
        if (index < regions.size()) {
          auto region = regions[index];
          auto regionSize = region.getSize();
          auto regionAddress = region.getAddress();
          if ((shared->offset <= regionSize) && (shared->length <= regionSize - shared->offset) &&
              (regionAddress + shared->offset >= regionAddress) &&
              !(regionAddress + shared->offset & (kPageSize - 1)) &&
              !(shared->length & (kPageSize - 1)) &&
              (regionAddress + shared->offset <= std::numeric_limits<uintptr_t>::max())) {
            device->apertureAddress = static_cast<uintptr_t>(regionAddress + shared->offset);
            device->apertureSize = shared->length;
          } else {
            desktop::base::logWarning("%s has an invalid host-visible shared-memory aperture.",
                                      name.c_str());
          }
        }
      }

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

    // The pump has to be running before anything is commanded, because every command waits for it.
    // From here it holds a reference to the device, which outlives this call -- so a failure below
    // keeps the device rather than freeing it out from under a coroutine. A device kept and failed
    // is one nothing is bound to, which is what the manager is told either way.
    auto &running = *device;
    devices_.push_back(std::move(device));
    executor_.spawn(pump(executor_, running));

    if (running.accelerated && !(co_await discoverVenus(executor_, running))) {
      running.accelerated = false;
      running.apertureFree.clear();
      running.venusCapset.clear();
    }

    // Everything above is the device; everything below is the picture, and it needs the queue that
    // start() built. A failure here is a device that answers nothing rather than one that answers
    // wrongly.
    if (!co_await present(running)) {
      running.transport->fail();
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }

    auto pair = desktop::base::Channel::create();
    running.provider = std::move(pair.first);

    servers_.push_back(std::make_unique<DeviceServer>(executor_, running));
    running.providerServer = std::make_unique<desktop::rpc::DeviceProvider::Server>(
        executor_, running.provider.handle(), *servers_.back());
    running.providerServer->start();

    // After the service exists, because a resize is something to tell it about.
    executor_.spawn(resizer(executor_, running, servers_.back()->display()));

    desktop::base::logInfo(
        "Took %s: %ux%u in a %ux%u framebuffer of %llu bytes in %llu physical runs, interrupt %u.",
        name.c_str(), running.width, running.height, kMaxWidth, kMaxHeight,
        static_cast<unsigned long long>(kFrameSize),
        static_cast<unsigned long long>(running.runs.size()), description.getInterruptNumber());

    if (running.accelerated) {
      desktop::base::logInfo("%s offers Venus capset %u and %llu MB of host-visible blob memory.",
                             name.c_str(), running.capsetVersion,
                             static_cast<unsigned long long>(running.apertureSize / (1024 * 1024)));
    }

    context.handles.provider = pair.second.release();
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

    uint64_t wanted = 0;
    uint64_t required = 0;
    if (device.onPci && device.apertureSize) {
      required = (uint64_t{1} << desktop::virtiogpu::kFeatureVirgl) |
                 (uint64_t{1} << desktop::virtiogpu::kFeatureResourceBlob) |
                 (uint64_t{1} << desktop::virtiogpu::kFeatureContextInit);
      wanted = required | (uint64_t{1} << kFeatureBlobAlignment);
    }
    uint64_t settled = 0;
    if (!device.transport->negotiate(wanted, settled)) {
      desktop::base::logError("Could not agree on features with %s.", device.name.c_str());
      return false;
    }
    device.negotiatedFeatures = settled;
    device.accelerated = required && ((settled & required) == required);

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

    // The pump's two signals and the request buffer's one, each a channel whose ends this process
    // holds both of. See signal() and drain().
    auto done = desktop::base::Channel::create();
    device.doneRead = std::move(done.first);
    device.doneWrite = std::move(done.second);
    auto change = desktop::base::Channel::create();
    device.changeRead = std::move(change.first);
    device.changeWrite = std::move(change.second);
    auto idle = desktop::base::Channel::create();
    device.idleRead = std::move(idle.first);
    device.idleWrite = std::move(idle.second);

    device.transport->startQueue(kControlQueue, size, device.queue.layout().descriptors,
                                 device.queue.layout().driverRing,
                                 device.queue.layout().deviceRing);
    device.transport->finish();
    return true;
  }

  // The picture: a resource, the memory behind it, and a scanout showing it.
  desktop::base::Async<bool> present(BoundDevice &device) {
    Commands commands(executor_, device);

    auto scanouts = device.transport->readConfiguration(
        offsetof(desktop::virtiogpu::Configuration, scanoutCount));
    if (!scanouts) {
      desktop::base::logError("%s has no scanout to show a picture on.", device.name.c_str());
      co_return false;
    }

    uint32_t width = 0;
    uint32_t height = 0;
    if (!co_await readDisplayInfo(commands, device, width, height)) {
      co_return false;
    }

    if (!width || !height) {
      desktop::base::logWarning("%s reports no enabled scanout, so it is given %ux%u.",
                                device.name.c_str(), kFallbackWidth, kFallbackHeight);
      width = kFallbackWidth;
      height = kFallbackHeight;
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

    // The protocol's scatter list, once, kept for every resource this memory will ever back. The
    // kernel sorted the physical pages, so a free run becomes one entry rather than one per page.
    device.runs.reserve(addresses.size());
    for (auto address : addresses) {
      if (!device.runs.empty() &&
          (device.runs.back().address + device.runs.back().length == address)) {
        device.runs.back().length += kPageSize;
        continue;
      }

      device.runs.push_back({static_cast<uint64_t>(address), static_cast<uint32_t>(kPageSize), 0});
    }

    co_return co_await reshape(commands, device, width, height);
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

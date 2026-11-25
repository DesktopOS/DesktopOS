/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Virtio GPU driver
 *   Desktop Drivers
 **********************************************************/
#include "protocol.h"
#include <virtio/pci.h>
#include <virtio/queue.h>
#include <virtio/transport.h>

#include <algorithm>
#include <base/async.h>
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
#include <base/system/futex.h>
#include <base/vmar.h>
#include <base/waiters.h>
#include <coroutine>
#include <deque>
#include <device.capnp.h>
#include <device.rpc.h>
#include <display.capnp.h>
#include <display.rpc.h>
#include <display/outputs.h>
#include <display/showing.h>
#include <gpu.capnp.h>
#include <gpu.rpc.h>
#include <gpu/progress.h>
#include <limits>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// A display: the same virtio device on both machines on different buses (virtio-gpu-pci on the PC,
// virtio-gpu-device on the virt board), as with the block and entropy drivers. It always serves
// <drivers/display.capnp>'s CPU framebuffer. A PCI function with the complete Venus feature set
// also serves <drivers/gpu.capnp> without changing that fallback.
class GpuResourceService;

namespace {

constexpr size_t kPageSize = 0x1000;

// The control queue, the only one used. The cursor queue is queue one and would need a hardware
// cursor.
constexpr uint16_t kControlQueue = 0;

// Two descriptors per command slot. See Slot.
constexpr uint16_t kQueueSize = 32;

// Allocate the framebuffer once at the maximum supported mode. Resizes reuse it because clients may
// retain mapped frame handles. Scattered pages avoid the physical allocator's 4 MB contiguous
// allocation limit.
constexpr uint32_t kMaxWidth = 3840;
constexpr uint32_t kMaxHeight = 2160;
constexpr uint32_t kBytesPerPixel = 4;
constexpr size_t kFrameSize = static_cast<size_t>(kMaxWidth) * kMaxHeight * kBytesPerPixel;
constexpr size_t kFramePages = (kFrameSize + kPageSize - 1) / kPageSize;

// The mode used when the device reports no enabled scanout. Everything above this driver lays out
// against the mode, so it cannot be empty.
constexpr uint32_t kFallbackWidth = 1024;
constexpr uint32_t kFallbackHeight = 768;

// The smallest mode passed on. A terminal divides the mode by its font cell, so a window dragged to
// nothing would otherwise produce a screen with no rows.
constexpr uint32_t kMinWidth = 320;
constexpr uint32_t kMinHeight = 200;
constexpr unsigned kFeatureBlobAlignment = 5;

// A virtio-gpu 2D resource has no stride: it is tightly packed, and a transfer's offset indexes
// that packing. So the mode is a prefix of the framebuffer, not a sub-rectangle, and its row pitch
// is fixed.
constexpr uint32_t strideFor(uint32_t width) { return width * kBytesPerPixel; }

// The DMA pool: the rings in the first page, then one large command slot, then small ones.
//
// Most commands fit in a small slot. Attach-backing carries one entry per physical run, and
// reserving for the worst case (every framebuffer page separate) keeps fragmentation from
// affecting whether it fits; a capset needs a large response. Those take the large slot, one at a
// time. A small slot is one page: its request, then its response.
constexpr size_t kAttachCommandSize = sizeof(desktop::virtiogpu::ResourceAttachBacking) +
                                      kFramePages * sizeof(desktop::virtiogpu::MemoryEntry);
constexpr size_t kRequestOffset = kPageSize;
constexpr size_t kRequestExtent = (kAttachCommandSize + kPageSize - 1) & ~(kPageSize - 1);
constexpr size_t kResponseOffset = kRequestOffset + kRequestExtent;
constexpr size_t kResponseExtent = 16 * kPageSize;
constexpr size_t kSmallSlotOffset = kResponseOffset + kResponseExtent;
constexpr size_t kSmallRequestExtent = 3 * kPageSize / 4;
constexpr size_t kSmallResponseExtent = kPageSize - kSmallRequestExtent;
constexpr size_t kMaximumSmallSlots = kQueueSize / 2 - 1;

// Small slots fenced commands may not take, kept for commands the host answers at once.
constexpr size_t kUnfencedSlots = 4;

// Commands a flush keeps outstanding at once, leaving at least one unfenced slot to others.
constexpr size_t kFlushPipeline = kUnfencedSlots - 1;

static_assert(kFrameSize % kPageSize == 0);

// Resource zero is reserved by the protocol to mean no resource, as on a scanout with no picture.
// Every other resource, a framebuffer's or a blob's, takes the next identifier.
constexpr uint32_t kNoResource = 0;

// Where one command is built and answered, in device-reachable memory.
//
// Commands are outstanding at once, each in its own slot, so a fenced submission the host holds
// until the GPU finishes does not stop a flush behind it. The pump finds a completion's slot by its
// head descriptor and resumes the command waiting on it.
struct Slot {
  uint8_t *request = nullptr;
  uint64_t requestAddress = 0;
  size_t requestExtent = 0;
  uint8_t *response = nullptr;
  uint64_t responseAddress = 0;
  size_t responseExtent = 0;

  bool held = false;
  bool fenced = false;
  bool outstanding = false;
  bool done = false;
  uint16_t head = 0;
  uint32_t written = 0;
  std::coroutine_handle<> waiter;
};

// A command waiting for a free slot of its size. Slots are handed to waiters in arrival order.
struct SlotWaiter {
  bool large = false;
  bool fenced = false;
  Slot *granted = nullptr;
  std::coroutine_handle<> handle;
};

// One of the device's scanouts, which Display serves as an output. See drivers/display.capnp.
struct Scanout {
  uint32_t index = 0;

  // What the host last reported: whether it shows the scanout, at what size, clamped to what this
  // driver can show, and the EDID it describes the scanout with, where the device gives EDIDs.
  bool connected = false;
  uint32_t reportedWidth = 0;
  uint32_t reportedHeight = 0;
  std::vector<uint8_t> edid;

  // The framebuffer, owned by this driver rather than carved from the pool, made the first time the
  // output is lit or its frame is asked for, and kept from then on, since a pageset handed out
  // cannot be revoked.
  //
  // Unlike the command pool it need not be contiguous, since attach-backing accepts a list of runs
  // of device addresses, so it is allocated through the device in scattered pages. The runs are
  // kept, since a resize attaches the same memory to a new resource.
  desktop::base::Pageset frame;
  desktop::base::Vmar frameMapping;
  uint8_t *pixels = nullptr;
  std::vector<desktop::virtiogpu::MemoryEntry> runs;

  // Whether the output is lit, its mode, and a change count. Callers pass the generation they last
  // saw to Output.watch, so no change can be missed. Unlit, the mode is zero and no resource is
  // shown.
  bool lit = false;
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t stride = 0;
  uint32_t generation = 0;
  uint32_t resourceId = kNoResource;

  // Whether Output.blank turned the picture off. The scanout then names no resource, and flushes
  // send nothing.
  bool blanked = false;

  // What the scanout shows, for Output.showing: the framebuffer, or a blob a context presented.
  desktop::display::Showing showing;

  // The blob on the scanout in place of the framebuffer, or kNoResource. A flush, a resize and
  // unblanking show the framebuffer again, as does the blob's destruction, so the scanout never
  // names a destroyed resource.
  uint32_t shownBlob = kNoResource;
};

// One device this driver took.
struct BoundDevice {
  explicit BoundDevice(desktop::base::Executor &executor)
      : executor(executor), display(executor), changes(executor), resumed(executor),
        released(executor) {}

  std::string name;
  desktop::base::Executor &executor;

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
  // The kernel's record of the device, through which its message interrupt is allocated and
  // which holds its DMA pool.
  desktop::base::Device access;
  desktop::base::Interrupt interrupt;
  desktop::base::Pageset dma;
  desktop::base::Vmar dmaMapping;

  // The pool, which holds the queue's rings and the slots, and the queue's size, for laying the
  // queue out again after a suspend reset the device.
  uint8_t *pool = nullptr;
  uint64_t poolAddress = 0;
  uint16_t queueSize = 0;

  // Slot zero is the large one. See Slot.
  std::vector<Slot> slots;
  std::deque<SlotWaiter *> slotWaiters;

  // Small slots held by fenced commands, which the host holds until GPU work completes. Capped
  // below the number of small slots, so a flush always finds one. See kUnfencedSlots.
  size_t fencedHeld = 0;

  // Every scanout the device has, in order, and a change count for Display.outputs. Blobs are
  // presented on the first.
  std::vector<std::unique_ptr<Scanout>> scanouts;
  uint32_t outputsGeneration = 1;

  // Every GPU resource of every connection, which Gpu.adopt finds by a channel it is served on.
  std::vector<GpuResourceService *> resources;

  // Asks the display service to destroy the Gpu connections, contexts and resources that have
  // closed and that nothing is still answering, which closes their channels: their callers are
  // gone, or the client let the context or resource go. See VirtioDisplay::reapGpu.
  void (*reapGpu)(void *) = nullptr;
  void *reapGpuState = nullptr;

  void requestReap() {
    if (reapGpu) {
      reapGpu(reapGpuState);
    }
  }

  // Present only when the PCI function negotiated the complete Venus transport. The aperture is
  // never mapped whole; each blob gets a bounded pageset for its allocated subrange.
  bool accelerated = false;
  uint64_t negotiatedFeatures = 0;
  //
  // `aperturePages` is the register window holding it, from the Device Manager, and the aperture
  // starts `apertureOffset` into it; each blob's pageset is a view of that window.
  desktop::base::Pageset aperturePages;
  uint64_t apertureOffset = 0;
  uint64_t apertureSize = 0;
  uint32_t blobAlignment = kPageSize;
  uint32_t capsetVersion = 0;
  std::vector<uint8_t> venusCapset;
  uint32_t nextContextId = 1;
  uint32_t nextResourceId = 1;

  struct ApertureRange {
    uint64_t offset;
    uint64_t size;
  };
  std::vector<ApertureRange> apertureFree;

  // Held while the displayed resource or mode is read or changed: by a flush, a resize, and a blob
  // scanout. Commands otherwise run concurrently.
  desktop::base::AsyncMutex display;

  // What the pump reports of a configuration change: a flag, and the resizer waiting for it.
  bool changed = false;
  desktop::base::Waiters changes;

  // Set between suspend and resume. A command built meanwhile waits in `resumed` before taking a
  // slot, and suspend waits in `released` for the ones already holding one.
  bool suspended = false;
  desktop::base::Waiters resumed;
  desktop::base::Waiters released;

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

namespace {
bool fits(const Slot &slot, size_t length, size_t expected) {
  return (length <= slot.requestExtent) && (expected <= slot.responseExtent);
}

// A free slot of the class a command needs, or null. A fenced command also needs room under the cap
// on fenced slots; with too few small slots for the cap, fenced commands take turns on one.
Slot *freeSlot(BoundDevice &device, bool large, bool fenced) {
  if (fenced) {
    auto small = device.slots.size() - 1;
    auto limit = small > kUnfencedSlots ? small - kUnfencedSlots : 1;
    if (device.fencedHeld >= limit) {
      return nullptr;
    }
  }

  auto first = large ? device.slots.begin() : device.slots.begin() + 1;
  auto last = large ? device.slots.begin() + 1 : device.slots.end();
  for (auto slot = first; slot != last; ++slot) {
    if (!slot->held) {
      return &*slot;
    }
  }
  return nullptr;
}

void take(BoundDevice &device, Slot &slot, bool fenced) {
  slot.held = true;
  slot.fenced = fenced;
  device.fencedHeld += fenced;
}

// Returns a slot to the pool, then hands free slots to waiters in arrival order. A waiter that
// cannot be served, such as a fenced command at the cap, does not hold up those behind it. Handed
// over directly, so a waiter resumed through the ready queue cannot find its slot taken by a later
// arrival.
void releaseSlot(BoundDevice &device, Slot &slot) {
  slot.held = false;
  if (slot.fenced) {
    slot.fenced = false;
    --device.fencedHeld;
  }
  device.released.notify();

  for (auto waiter = device.slotWaiters.begin(); waiter != device.slotWaiters.end();) {
    auto *free = freeSlot(device, (*waiter)->large, (*waiter)->fenced);
    if (!free) {
      ++waiter;
      continue;
    }

    auto *taker = *waiter;
    waiter = device.slotWaiters.erase(waiter);
    take(device, *free, taker->fenced);
    taker->granted = free;
    device.executor.ready(taker->handle);
  }
}

// Takes a free slot of the size a command needs, waiting in arrival order if none can be had.
struct SlotAwaiter {
  BoundDevice &device;
  SlotWaiter waiter;

  bool await_ready() {
    auto *free = freeSlot(device, waiter.large, waiter.fenced);
    if (!free) {
      return false;
    }

    take(device, *free, waiter.fenced);
    waiter.granted = free;
    return true;
  }

  void await_suspend(std::coroutine_handle<> handle) {
    waiter.handle = handle;
    device.slotWaiters.push_back(&waiter);
  }

  Slot &await_resume() const noexcept { return *waiter.granted; }
};

// Suspends until the pump reports the slot's command complete.
struct CompletionAwaiter {
  Slot &slot;
  bool await_ready() const noexcept { return slot.done; }
  void await_suspend(std::coroutine_handle<> handle) noexcept { slot.waiter = handle; }
  void await_resume() const noexcept {}
};
} // namespace

// Builds commands and sends each to the device, waiting for its response.
//
// A command is built in this object's own memory and copied into a free slot when sent, so
// several of these can be sending at once. Each send is a round trip: the caller waits for its
// response, but not for any other command. The response is copied back before the slot is
// released, so answer() stays valid until the next send.
class Commands {
public:
  // `capacity` bounds the largest command built here. `restoring` lets resume send while every
  // other command waits for it to finish.
  explicit Commands(BoundDevice &device, size_t capacity = kSmallRequestExtent,
                    bool restoring = false)
      : device_(device), request_(capacity), restoring_(restoring) {}

  // Sends `length` bytes of the built command and waits for `expected` bytes of response. False if
  // the device refused, responded unexpectedly, or the queue rejected the chain.
  desktop::base::Async<bool> send(size_t length, size_t expected) {
    if (!co_await begin(length, expected)) {
      co_return false;
    }
    co_return co_await end();
  }

  // The first half of send: queues the command, so a command queued after this returns reaches the
  // device after it. end() must follow, and nothing else may be built here in between.
  //
  // `following` says the caller still holds a slot for an earlier command it began, as a pipeline
  // does. Such a command does not wait for a resume: suspend waits for that slot, so the device
  // has not been reset, and waiting would leave each waiting for the other.
  desktop::base::Async<bool> begin(size_t length, size_t expected, bool following = false) {
    if ((length > request_.size()) || (length > kRequestExtent) || (expected > kResponseExtent)) {
      desktop::base::logError("%s's command buffers are too small for the request.",
                              device_.name.c_str());
      co_return false;
    }

    while (device_.suspended && !restoring_ && !following) {
      co_await device_.resumed;
    }

    auto fenced = (reinterpret_cast<const desktop::virtiogpu::Header *>(request_.data())->flags &
                   desktop::virtiogpu::kFlagFence) != 0;
    auto large = !fits(device_.slots.back(), length, expected);
    auto &slot = co_await SlotAwaiter{device_, {large, fenced, nullptr, {}}};

    __builtin_memcpy(slot.request, request_.data(), length);

    // The response is cleared before sending, so a response type read back was written by the
    // device, not left by the previous command in this slot.
    __builtin_memset(slot.response, 0, expected);

    desktop::virtio::Queue::Buffer buffers[2] = {
        {slot.requestAddress, static_cast<uint32_t>(length), false},
        {slot.responseAddress, static_cast<uint32_t>(expected), true},
    };

    slot.done = false;
    slot.written = 0;
    slot.waiter = {};
    if (!device_.queue.offer(buffers, 2, slot.head)) {
      releaseSlot(device_, slot);
      co_return false;
    }

    slot.outstanding = true;
    device_.transport->notify(kControlQueue);
    slot_ = &slot;
    expected_ = expected;
    co_return true;
  }

  // The second half of send: waits for the queued command's response.
  desktop::base::Async<bool> end() {
    auto &slot = *std::exchange(slot_, nullptr);

    // The interrupt belongs to pump(). A configuration change shares the line with command
    // completion, and waiting here would consume and lose a resize notification.
    co_await CompletionAwaiter{slot};

    auto written = slot.written;
    response_.resize(expected_);
    __builtin_memcpy(response_.data(), slot.response, expected_);
    releaseSlot(device_, slot);

    if (written < expected_) {
      desktop::base::logError("%s returned a %u-byte response; %llu were required.",
                              device_.name.c_str(), written,
                              static_cast<unsigned long long>(expected_));
      co_return false;
    }

    auto type = reinterpret_cast<const desktop::virtiogpu::Header *>(response_.data())->type;
    if (!desktop::virtiogpu::succeeded(type)) {
      desktop::base::logError("%s rejected the command with %x.", device_.name.c_str(), type);
      co_return false;
    }

    co_return true;
  }

  // The command being built, typed as the command. Bytes past it (a submission's payload, a list of
  // memory entries) follow it in the same buffer, up to the capacity.
  template <typename T> T &as(uint32_t type) {
    if (sizeof(T) > request_.size()) {
      request_.resize(sizeof(T));
    }
    auto &command = *reinterpret_cast<T *>(request_.data());
    __builtin_memset(&command, 0, sizeof(T));
    command.header.type = type;
    return command;
  }

  // A command consisting only of its header, such as get-display-info.
  void bare(uint32_t type) {
    auto &header = *reinterpret_cast<desktop::virtiogpu::Header *>(request_.data());
    __builtin_memset(&header, 0, sizeof(header));
    header.type = type;
  }

  const uint8_t *answer() const { return response_.data(); }

private:
  BoundDevice &device_;
  std::vector<uint8_t> request_;
  std::vector<uint8_t> response_;

  // The command begin() queued and end() has yet to wait for.
  Slot *slot_ = nullptr;
  size_t expected_ = 0;
  bool restoring_ = false;
};

namespace {

// The only waiter on the interrupt.
//
// A virtio device raises one line for two unrelated events: a completed buffer and a configuration
// change. The waiter must handle both, so it cannot be the coroutine that sent a command, which
// would acknowledge and lose a resize while looking for its completion.
desktop::base::Task pump(desktop::base::Executor &executor, BoundDevice &device) {
  for (;;) {
    auto status = co_await desktop::base::Awaitable(executor, device.interrupt.handle());
    if (status != desktop::SystemCallError::kSuccess) {
      desktop::base::logError("Waiting for %s's interrupt failed with %ld.", device.name.c_str(),
                              static_cast<long>(status));
      co_return;
    }

    // The device first, then the kernel. The device keeps asserting the line until its interrupt
    // status is acknowledged, so acknowledging the kernel object first would unmask a
    // still-asserted line and immediately re-enter here.
    auto raised = device.transport->interruptStatus();
    if (raised) {
      device.transport->acknowledgeInterrupt(raised);
    }

    device.interrupt.acknowledge();

    // Read again now the notifications are discarded. A configuration change the device made
    // between the read above and the acknowledgement set its bit and sent a notification the
    // acknowledgement discarded, so without this it would wait for the next completion. A queue
    // needs no second read: it is drained below, after the acknowledgement.
    auto again = device.transport->interruptStatus();
    if (again) {
      device.transport->acknowledgeInterrupt(again);
      raised |= again;
    }

    // Drain the queue regardless of the status bits. Taking a completion is what frees its
    // descriptors, and reading the ring only when a bit is set would fill it if the status were
    // misread. Fenced commands complete when their fence retires, so completions arrive in any
    // order; each is matched to its slot by the head descriptor.
    uint16_t descriptor = 0;
    uint32_t written = 0;
    while (device.queue.take(descriptor, written)) {
      auto matched = false;
      for (auto &slot : device.slots) {
        if (slot.outstanding && (slot.head == descriptor)) {
          slot.outstanding = false;
          slot.done = true;
          slot.written = written;
          if (slot.waiter) {
            executor.ready(std::exchange(slot.waiter, {}));
          }
          matched = true;
          break;
        }
      }

      if (!matched) {
        desktop::base::logWarning("%s completed descriptor %u, which no command holds.",
                                  device.name.c_str(), descriptor);
      }
    }

    if (!(raised & desktop::virtio::Transport::kInterruptConfigurationChanged)) {
      continue;
    }

    // Read and acknowledge what the device reports changed. Cleared here rather than where it is
    // handled, since the bits are the device's record of what it raised; leaving them set repeats
    // the event.
    auto events = device.transport->readConfiguration(
        offsetof(desktop::virtiogpu::Configuration, eventsRead));
    if (!events) {
      continue;
    }

    device.transport->writeConfiguration(offsetof(desktop::virtiogpu::Configuration, eventsClear),
                                         events);

    if (events & desktop::virtiogpu::kEventDisplay) {
      device.changed = true;
      device.changes.notify();
    }
  }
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

// Clamps a size the host reports to what this driver shows: the ceiling is the framebuffer's
// memory, and the floor keeps the screen able to hold characters.
void clamp(uint32_t &width, uint32_t &height) {
  width = (width > kMaxWidth) ? kMaxWidth : ((width < kMinWidth) ? kMinWidth : width);
  height = (height > kMaxHeight) ? kMaxHeight : ((height < kMinHeight) ? kMinHeight : height);
}

// What the host reports of every scanout: whether it shows it, and at what size. A scanout reported
// disabled, or with no size, is not connected. Where the device gives EDIDs, a connected scanout's
// is asked for again whenever it connects or its size changes, since QEMU describes the size it
// was given as the display's preferred mode; a scanout whose EDID cannot be read goes without.
desktop::base::Async<bool> readDisplays(Commands &commands, BoundDevice &device) {
  commands.bare(desktop::virtiogpu::kCmdGetDisplayInfo);
  if (!co_await commands.send(sizeof(desktop::virtiogpu::Header),
                              sizeof(desktop::virtiogpu::DisplayInfo))) {
    co_return false;
  }
  // Copied, since asking for an EDID reuses the answer's buffer.
  auto info = *reinterpret_cast<const desktop::virtiogpu::DisplayInfo *>(commands.answer());

  auto edids = (device.negotiatedFeatures & (uint64_t{1} << desktop::virtiogpu::kFeatureEdid)) != 0;
  for (auto &scanout : device.scanouts) {
    const auto &reported = info.displays[scanout->index];
    uint32_t width = reported.enabled ? reported.rect.width : 0;
    uint32_t height = reported.enabled ? reported.rect.height : 0;
    desktop::base::logDebug("%s scanout %u is %ux%u and is %s.", device.name.c_str(),
                            scanout->index, reported.rect.width, reported.rect.height,
                            reported.enabled ? "enabled" : "disabled");
    if (width && height) {
      clamp(width, height);
    } else {
      width = 0;
      height = 0;
    }

    auto moved = (width != scanout->reportedWidth) || (height != scanout->reportedHeight);
    scanout->connected = width && height;
    scanout->reportedWidth = width;
    scanout->reportedHeight = height;
    if (!scanout->connected) {
      scanout->edid.clear();
      continue;
    }
    if (!edids || (!moved && !scanout->edid.empty())) {
      continue;
    }

    auto &asked = commands.as<desktop::virtiogpu::GetEdid>(desktop::virtiogpu::kCmdGetEdid);
    asked.scanoutId = scanout->index;
    if (co_await commands.send(sizeof(asked), sizeof(desktop::virtiogpu::Edid))) {
      // QEMU gives the whole kilobyte whatever the EDID's length, so a base block's count of
      // extensions says how much of it there is.
      const auto &answer = *reinterpret_cast<const desktop::virtiogpu::Edid *>(commands.answer());
      auto size = std::min(answer.size, desktop::virtiogpu::kMaxEdid);
      constexpr uint32_t kBlock = 128;
      if (size >= kBlock) {
        size = std::min(size, kBlock * (1 + answer.edid[126]));
      }
      scanout->edid.assign(answer.edid, answer.edid + size);
    } else {
      scanout->edid.clear();
    }
  }
  co_return true;
}

// Describes a scanout's framebuffer to the device as its runs of physical pages.
//
// Always the whole framebuffer, even for a resource covering only its start. A resource is tightly
// packed and the device reads only width times height, so extra backing costs only a longer
// command, and a resize attaches exactly what the first attach did.
desktop::base::Async<bool> attachBacking(Commands &commands, const Scanout &scanout,
                                         uint32_t resourceId) {
  auto &attached = commands.as<desktop::virtiogpu::ResourceAttachBacking>(
      desktop::virtiogpu::kCmdResourceAttachBacking);
  attached.resourceId = resourceId;
  attached.entryCount = static_cast<uint32_t>(scanout.runs.size());

  auto *entries = reinterpret_cast<desktop::virtiogpu::MemoryEntry *>(&attached + 1);
  for (size_t index = 0; index < scanout.runs.size(); ++index) {
    entries[index] = scanout.runs[index];
  }

  co_return co_await commands.send(sizeof(desktop::virtiogpu::ResourceAttachBacking) +
                                       scanout.runs.size() *
                                           sizeof(desktop::virtiogpu::MemoryEntry),
                                   sizeof(desktop::virtiogpu::Header));
}

// Copies rectangles of a scanout's framebuffer to the device and shows them. The caller holds the
// display lock and has clipped the rectangles to the mode.
//
// Two commands each: the pixels are in this process's memory while the device's copy of the
// resource is elsewhere, so transfer copies a rectangle and flush displays it. Skipping the
// transfer would show the previous frame. Every transfer is queued before any flush, so the
// rectangles reach the screen together.
//
// Up to one command per element of `pipeline` is outstanding at once: the device answers commands
// in the order they were queued, so each is sent without waiting for the one before. Each holds a
// slot until answered, so a pipeline must leave slots for other commands. One element sends a
// command at a time. False if any command failed, though every one is still answered first.
desktop::base::Async<bool> show(std::span<Commands> pipeline, const Scanout &scanout,
                                std::span<const desktop::virtiogpu::Rect> rectangles) {
  auto okay = true;
  auto total = 2 * rectangles.size();
  size_t sent = 0;
  size_t answered = 0;

  for (; sent < total; ++sent) {
    if (sent - answered == pipeline.size()) {
      okay = co_await pipeline[answered++ % pipeline.size()].end() && okay;
    }

    auto &commands = pipeline[sent % pipeline.size()];
    auto &rectangle = rectangles[(sent < rectangles.size()) ? sent : sent - rectangles.size()];
    auto began = false;
    if (sent < rectangles.size()) {
      auto &transfer = commands.as<desktop::virtiogpu::TransferToHost2d>(
          desktop::virtiogpu::kCmdTransferToHost2d);
      transfer.rect = rectangle;
      transfer.offset = static_cast<uint64_t>(rectangle.y) * scanout.stride +
                        static_cast<uint64_t>(rectangle.x) * kBytesPerPixel;
      transfer.resourceId = scanout.resourceId;
      began = co_await commands.begin(sizeof(transfer), sizeof(desktop::virtiogpu::Header),
                                      sent > answered);
    } else {
      auto &shown =
          commands.as<desktop::virtiogpu::ResourceFlush>(desktop::virtiogpu::kCmdResourceFlush);
      shown.rect = rectangle;
      shown.resourceId = scanout.resourceId;
      began = co_await commands.begin(sizeof(shown), sizeof(desktop::virtiogpu::Header),
                                      sent > answered);
    }

    // Nothing more is sent: a flush whose transfer was never queued would show the previous frame.
    if (!began) {
      okay = false;
      break;
    }
  }

  while (answered < sent) {
    okay = co_await pipeline[answered++ % pipeline.size()].end() && okay;
  }
  co_return okay;
}

// The whole of a scanout's mode, one command at a time.
desktop::base::Async<bool> showAll(Commands &commands, const Scanout &scanout) {
  desktop::virtiogpu::Rect everything{0, 0, scanout.width, scanout.height};
  co_return co_await show(std::span(&commands, 1), scanout, std::span(&everything, 1));
}

// Points a scanout back at its framebuffer from a presented blob. The framebuffer resource holds
// every transfer made meanwhile, so nothing is transferred: with `whole` all of it is flushed, and
// without, the caller, an Output.flush, transfers and flushes what it changed. The caller holds
// `device.display`.
desktop::base::Async<bool> leaveBlob(Commands &commands, Scanout &scanout, bool whole) {
  if (scanout.shownBlob == kNoResource) {
    co_return true;
  }

  auto &set = commands.as<desktop::virtiogpu::SetScanout>(desktop::virtiogpu::kCmdSetScanout);
  set.rect = {0, 0, scanout.width, scanout.height};
  set.scanoutId = scanout.index;
  set.resourceId = scanout.resourceId;
  auto okay = co_await commands.send(sizeof(set), sizeof(desktop::virtiogpu::Header));
  if (okay && whole) {
    auto &flushed =
        commands.as<desktop::virtiogpu::ResourceFlush>(desktop::virtiogpu::kCmdResourceFlush);
    flushed.rect = {0, 0, scanout.width, scanout.height};
    flushed.resourceId = scanout.resourceId;
    okay = co_await commands.send(sizeof(flushed), sizeof(desktop::virtiogpu::Header));
  }

  scanout.shownBlob = kNoResource;
  scanout.showing.framebufferShown();
  co_return okay;
}

// Points a scanout at a new resource of the given size over its framebuffer, which lights it if it
// was not.
//
// The new resource is created, backed and shown before the old one is destroyed, so the scanout
// never names a destroyed resource. A blanked output is left blank; unblanking shows the new
// resource. The caller holds `device.display`.
desktop::base::Async<bool> reshape(Commands &commands, BoundDevice &device, Scanout &scanout,
                                   uint32_t width, uint32_t height) {
  auto wanted = device.nextResourceId++;

  auto &created =
      commands.as<desktop::virtiogpu::ResourceCreate2d>(desktop::virtiogpu::kCmdResourceCreate2d);
  created.resourceId = wanted;
  created.format = desktop::virtiogpu::kFormatB8G8R8X8;
  created.width = width;
  created.height = height;

  if (!co_await commands.send(sizeof(created), sizeof(desktop::virtiogpu::Header))) {
    co_return false;
  }

  if (!co_await attachBacking(commands, scanout, wanted)) {
    co_return false;
  }

  if (!scanout.blanked) {
    auto &set = commands.as<desktop::virtiogpu::SetScanout>(desktop::virtiogpu::kCmdSetScanout);
    set.rect = {0, 0, width, height};
    set.scanoutId = scanout.index;
    set.resourceId = wanted;

    if (!co_await commands.send(sizeof(set), sizeof(desktop::virtiogpu::Header))) {
      co_return false;
    }
  }

  if (!scanout.blanked && (scanout.shownBlob != kNoResource)) {
    scanout.shownBlob = kNoResource;
    scanout.showing.framebufferShown();
  }

  // Reported by send() but not fatal here. The screen already shows the new resource, so a failure
  // to release the old one only leaks device memory.
  if (scanout.resourceId != kNoResource) {
    auto &dropped =
        commands.as<desktop::virtiogpu::ResourceUnref>(desktop::virtiogpu::kCmdResourceUnref);
    dropped.resourceId = scanout.resourceId;
    (void)co_await commands.send(sizeof(dropped), sizeof(desktop::virtiogpu::Header));
  }

  scanout.resourceId = wanted;
  scanout.lit = true;
  scanout.width = width;
  scanout.height = height;
  scanout.stride = strideFor(width);
  ++scanout.generation;
  co_return true;
}

// Puts a scanout out: it shows no resource, and its resource goes, and lit again it is not blanked.
// Its framebuffer stays, for the callers that mapped it. The caller holds `device.display`.
desktop::base::Async<bool> unlight(Commands &commands, Scanout &scanout) {
  auto &set = commands.as<desktop::virtiogpu::SetScanout>(desktop::virtiogpu::kCmdSetScanout);
  set.rect = {};
  set.scanoutId = scanout.index;
  set.resourceId = kNoResource;
  auto okay = co_await commands.send(sizeof(set), sizeof(desktop::virtiogpu::Header));

  if (scanout.shownBlob != kNoResource) {
    scanout.shownBlob = kNoResource;
    scanout.showing.framebufferShown();
  }
  if (scanout.resourceId != kNoResource) {
    auto &dropped =
        commands.as<desktop::virtiogpu::ResourceUnref>(desktop::virtiogpu::kCmdResourceUnref);
    dropped.resourceId = scanout.resourceId;
    (void)co_await commands.send(sizeof(dropped), sizeof(desktop::virtiogpu::Header));
  }

  scanout.resourceId = kNoResource;
  scanout.lit = false;
  scanout.blanked = false;
  scanout.width = 0;
  scanout.height = 0;
  scanout.stride = 0;
  ++scanout.generation;
  co_return okay;
}

// Makes a scanout's framebuffer, at the largest mode, if it has none: a virtually contiguous
// mapping over individually allocated pages, and the protocol's scatter list for them. False if
// the memory cannot be had.
bool allocateFrame(BoundDevice &device, Scanout &scanout) {
  if (scanout.pixels) {
    return true;
  }

  // One device address per page in logical order, the order attach-backing describes to the
  // device.
  std::vector<uint64_t> addresses(kFramePages);
  try {
    scanout.frame = device.access.allocate(kFrameSize, 0, addresses.data());
    scanout.frameMapping = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, kFrameSize);
    scanout.pixels = reinterpret_cast<uint8_t *>(scanout.frameMapping.map(
        scanout.frame, kFrameSize, desktop::MemoryPermissions::kReadWrite,
        desktop::MemoryCache::kWriteBack, 0, scanout.frameMapping.start()));
  } catch (const std::exception &thrown) {
    desktop::base::logError("Could not make a framebuffer for %s's output %u: %s.",
                            device.name.c_str(), scanout.index, thrown.what());
    return false;
  }

  // Cleared to black rather than left with whatever the allocator provided, which could be
  // another process's freed memory.
  __builtin_memset(scanout.pixels, 0, kFrameSize);

  // The kernel sorted the pages by address, so each contiguous run becomes one entry rather than
  // one per page.
  scanout.runs.reserve(addresses.size());
  for (auto address : addresses) {
    if (!scanout.runs.empty() &&
        (scanout.runs.back().address + scanout.runs.back().length == address)) {
      scanout.runs.back().length += kPageSize;
      continue;
    }

    scanout.runs.push_back({static_cast<uint64_t>(address), static_cast<uint32_t>(kPageSize), 0});
  }
  return true;
}

// Lights a connected scanout at the size the host reports, making its framebuffer first if it has
// none. The caller holds `device.display`.
desktop::base::Async<bool> light(Commands &commands, BoundDevice &device, Scanout &scanout) {
  if (!allocateFrame(device, scanout)) {
    co_return false;
  }
  co_return co_await reshape(commands, device, scanout, scanout.reportedWidth,
                             scanout.reportedHeight);
}

// The features the Venus transport needs, which only a PCI function with a host-visible aperture
// can offer. Zero otherwise.
uint64_t acceleratedFeatures(const BoundDevice &device) {
  if (!device.onPci || !device.apertureSize) {
    return 0;
  }

  return (uint64_t{1} << desktop::virtiogpu::kFeatureVirgl) |
         (uint64_t{1} << desktop::virtiogpu::kFeatureResourceBlob) |
         (uint64_t{1} << desktop::virtiogpu::kFeatureContextInit);
}

// Takes the device from reset to running, with its control queue empty: at bind, and again on
// waking from suspend, which reset it. Negotiates the same features each time.
bool configure(BoundDevice &device) {
  device.transport->begin();

  // After the reset, not before: a device reset clears the MSI-X capability, so a function
  // programmed before begin() would silently fall back to an unrouted pin.
  if (device.onPci) {
    const char *reason = nullptr;
    if (!device.pci.useMessageInterrupt(device.bars, device.messageAddress, device.messageData,
                                        reason)) {
      desktop::base::logError("Could not allocate an interrupt for %s: %s.", device.name.c_str(),
                              reason);
      return false;
    }
  }

  // EDIDs whether or not the device is accelerated: they describe the outputs.
  auto required = acceleratedFeatures(device);
  auto wanted = (required ? (required | (uint64_t{1} << kFeatureBlobAlignment)) : 0) |
                (uint64_t{1} << desktop::virtiogpu::kFeatureEdid);
  uint64_t settled = 0;
  if (!device.transport->negotiate(wanted, settled)) {
    desktop::base::logError("Feature negotiation with %s failed.", device.name.c_str());
    return false;
  }
  device.negotiatedFeatures = settled;

  auto maximum = device.transport->queueSizeMax(kControlQueue);
  if (!maximum) {
    desktop::base::logError("%s has no control queue.", device.name.c_str());
    return false;
  }

  auto size = maximum < kQueueSize ? maximum : kQueueSize;
  if (!device.queue.create(size, device.pool, device.poolAddress, kRequestOffset)) {
    desktop::base::logError("%s's queue does not fit in its memory.", device.name.c_str());
    return false;
  }

  device.queueSize = size;
  device.transport->startQueue(kControlQueue, size, device.queue.layout().descriptors,
                               device.queue.layout().driverRing, device.queue.layout().deviceRing);
  device.transport->finish();
  return true;
}

// Gives a device reset by a suspend back what its outputs showed: each lit scanout's resource,
// backed by the same framebuffer, on the scanout unless the output is blanked, and its whole
// contents.
desktop::base::Async<bool> restore(BoundDevice &device) {
  Commands commands(device, kRequestExtent, true);

  for (auto &scanout : device.scanouts) {
    // The reset took any presented blob with the contexts.
    if (scanout->shownBlob != kNoResource) {
      scanout->shownBlob = kNoResource;
      scanout->showing.framebufferShown();
    }
    if (!scanout->lit) {
      continue;
    }

    auto &created =
        commands.as<desktop::virtiogpu::ResourceCreate2d>(desktop::virtiogpu::kCmdResourceCreate2d);
    created.resourceId = scanout->resourceId;
    created.format = desktop::virtiogpu::kFormatB8G8R8X8;
    created.width = scanout->width;
    created.height = scanout->height;
    if (!co_await commands.send(sizeof(created), sizeof(desktop::virtiogpu::Header)) ||
        !co_await attachBacking(commands, *scanout, scanout->resourceId)) {
      co_return false;
    }

    if (scanout->blanked) {
      continue;
    }

    auto &set = commands.as<desktop::virtiogpu::SetScanout>(desktop::virtiogpu::kCmdSetScanout);
    set.rect = {0, 0, scanout->width, scanout->height};
    set.scanoutId = scanout->index;
    set.resourceId = scanout->resourceId;
    if (!co_await commands.send(sizeof(set), sizeof(desktop::virtiogpu::Header)) ||
        !co_await showAll(commands, *scanout)) {
      co_return false;
    }
  }
  co_return true;
}

desktop::base::Async<bool> discoverVenus(desktop::base::Executor &executor, BoundDevice &device) {
  Commands commands(device);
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

    const auto capsetId = info.id;
    const auto capsetVersion = info.maximumVersion;
    const auto capsetSize = info.maximumSize;
    if (!capsetSize || (capsetSize > kResponseExtent - sizeof(desktop::virtiogpu::Header))) {
      desktop::base::logWarning("%s's Venus capset is an unsupported size (%u bytes).",
                                device.name.c_str(), capsetSize);
      co_return false;
    }

    auto &get = commands.as<desktop::virtiogpu::GetCapset>(desktop::virtiogpu::kCmdGetCapset);
    get.id = capsetId;
    get.version = capsetVersion;
    auto responseSize = sizeof(desktop::virtiogpu::Header) + capsetSize;
    if (!co_await commands.send(sizeof(get), responseSize)) {
      co_return false;
    }

    const auto &capset = *reinterpret_cast<const desktop::virtiogpu::Capset *>(commands.answer());
    if (capset.header.type != desktop::virtiogpu::kRespOkCapset) {
      co_return false;
    }

    device.capsetVersion = capsetVersion;
    device.venusCapset.assign(capset.data, capset.data + capsetSize);
    device.blobAlignment = (device.negotiatedFeatures & (uint64_t{1} << kFeatureBlobAlignment))
                               ? device.transport->readConfiguration(
                                     offsetof(desktop::virtiogpu::Configuration, blobAlignment))
                               : kPageSize;
    if (!device.blobAlignment)
      device.blobAlignment = kPageSize;
#if defined(__aarch64__)
    // Apple Silicon's HVF memory slots use the host's 16 KB page size. A smaller blob can make
    // QEMU submit a slot that HVF cannot represent.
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
  GpuContextState(desktop::base::Executor &executor, uint32_t id, uint32_t timelines)
      : id(id), timelines(timelines), idle(executor) {}

  uint32_t id = 0;
  uint32_t timelines = 0;
  uint32_t nextSequence = 1;

  // Sequences issued and not yet answered. Fenced commands complete out of order, so a token is
  // complete when it was issued and is not here, not when it is below the latest completion.
  std::vector<uint32_t> pending;

  // Commands of this context sent and not yet answered, which closing waits out: the host must not
  // see the context destroyed under a fence it has still to retire.
  uint32_t inFlight = 0;
  desktop::base::Waiters idle;

  bool closing = false;
  bool closed = false;

  // Whether the channels createBlob answers with may show their resources on the screen: the
  // context was made through the display's accelerator, not the gpu device. A resource adopted
  // through the accelerator may be shown whichever made it.
  bool presents = false;

  // The page the client reads completions from; see <gpu/progress.h>. Owned by the context service.
  desktop_gpu_progress *progress = nullptr;

  // Records a completed submission for the client, and wakes any client waiting for a change.
  void publish(uint32_t timeline, uint32_t sequence) {
    auto *completed = &progress->completed[timeline];
    if (sequence > __atomic_load_n(completed, __ATOMIC_RELAXED)) {
      __atomic_store_n(completed, sequence, __ATOMIC_RELEASE);
    }
    changed();
  }

  // Marks the context lost after a submission failed, so a client waiting on it stops.
  void lose() {
    __atomic_store_n(&progress->lost, 1u, __ATOMIC_RELEASE);
    changed();
  }

  bool completed(uint32_t sequence) const {
    return sequence && (sequence < nextSequence) &&
           (std::find(pending.begin(), pending.end(), sequence) == pending.end());
  }

  void finish(uint32_t sequence) { std::erase(pending, sequence); }

private:
  void changed() {
    __atomic_fetch_add(&progress->generation, 1u, __ATOMIC_RELEASE);
    desktop::base::futexWake(reinterpret_cast<int *>(&progress->generation),
                             std::numeric_limits<size_t>::max());
  }
};

// Counts a command against its context for as long as this lives. See GpuContextState::inFlight.
class InFlight {
public:
  explicit InFlight(GpuContextState &context) : context_(context) { ++context_.inFlight; }
  InFlight(const InFlight &) = delete;
  InFlight &operator=(const InFlight &) = delete;
  ~InFlight() {
    if (!--context_.inFlight) {
      context_.idle.notify();
    }
  }

private:
  GpuContextState &context_;
};

// One blob, served on each channel it has been given on: the one createBlob answered with, and any
// share or adopt made since. It is released when the last closes, or at once by destroy or its
// context's closing. Each channel may present or not, as the connection it was made or adopted
// through could; a share is like the channel it came from. Every channel names the same virtio
// resource, which belongs to the context that made it.
class GpuResourceService : public desktop::rpc::GpuResource::Service {
public:
  GpuResourceService(desktop::base::Executor &executor, BoundDevice &device,
                     GpuContextState &context, uint32_t id, uint32_t flags, uint64_t blobId,
                     uint64_t size)
      : executor_(executor), device_(device), context_(context), id_(id), flags_(flags),
        blobId_(blobId), size_(size) {
    device_.resources.push_back(this);
  }

  ~GpuResourceService() override { std::erase(device_.resources, this); }

  // Serves the resource on another channel, which may present if `presents`.
  void serve(desktop::base::Channel channel, bool presents) {
    auto channelId = channel.id();
    auto server =
        std::make_unique<desktop::rpc::GpuResource::Server>(executor_, std::move(channel), *this);
    server->onEnded(
        [](void *opaque) {
          auto &service = *static_cast<GpuResourceService *>(opaque);
          if (!--service.channels_) {
            service.scheduleClose();
          }
          service.device_.requestReap();
        },
        this);
    server->start();
    ++channels_;
    servers_.push_back({std::move(server), channelId, presents});
  }

  // Whether this resource is served on the channel whose object ID is `channel`, and can still be
  // served on another.
  bool serves(uint64_t channel) const {
    return !closed_ && !closing_ && !context_.closing && !context_.closed &&
           std::any_of(servers_.begin(), servers_.end(), [channel](const auto &served) {
             return (served.channel == channel) && !served.server->finished();
           });
  }

  desktop::base::rpc::Handled share(ShareContext context) override {
    if (closed_ || closing_ || context_.closing) {
      context.fail(desktop::SystemCallError::kCanceled);
      co_return;
    }
    auto pair = desktop::base::Channel::create();
    serve(std::move(pair.first), presentsFor(context.replyTarget()));
    context.handles.resource = std::move(pair.second);
    context.reply();
    co_return;
  }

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
    auto held = co_await lock_.lock();
    if (closed_ || context_.closing) {
      context.fail(desktop::SystemCallError::kCanceled);
      co_return;
    }
    if (!(flags_ & desktop::virtiogpu::kBlobFlagMappable)) {
      context.fail(desktop::SystemCallError::kAccessDenied);
      co_return;
    }

    if (!mapped_) {
      auto offset = allocateAperture(device_, size_);
      if (offset == std::numeric_limits<uint64_t>::max()) {
        context.fail(desktop::SystemCallError::kNoMemory);
        co_return;
      }

      InFlight counted(context_);
      Commands commands(device_);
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
        mappedView_ = device_.aperturePages.createView(
            static_cast<size_t>(device_.apertureOffset + offset), static_cast<size_t>(size_),
            cache_, desktop::kPagesetRevocable);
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
      context.handles.pages = std::move(shared);
      context.results().setCache(static_cast<uint32_t>(cache_));
      context.reply();
    } catch (const std::exception &) {
      context.fail(desktop::SystemCallError::kNoMemory);
    }
    co_return;
  }

  desktop::base::rpc::Handled unmap(UnmapContext context) override {
    auto held = co_await lock_.lock();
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
    auto held = co_await lock_.lock();
    if (closed_ || context_.closing) {
      context.fail(desktop::SystemCallError::kCanceled);
      co_return;
    }
    if (!presentsFor(context.replyTarget())) {
      context.fail(desktop::SystemCallError::kAccessDenied);
      co_return;
    }

    auto width = context.params().getWidth();
    auto height = context.params().getHeight();
    auto stride = context.params().getStride();
    auto offset = context.params().getOffset();
    // Only linear: a virtio-gpu scanout has no other layout, nor compression metadata. And only the
    // 32-bit formats, which virtio-gpu numbers as <gpu/native.h> does, since the format is passed
    // on as it is.
    auto format = context.params().getFormat();
    if (((format != desktop::virtiogpu::kFormatB8G8R8A8) &&
         (format != desktop::virtiogpu::kFormatB8G8R8X8)) ||
        context.params().getModifier() || context.params().getMetaOffset() ||
        context.params().getMetaPitch() || !width || !height || (stride < width * kBytesPerPixel) ||
        (offset > size_) || (static_cast<uint64_t>(stride) * height > size_ - offset)) {
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }

    auto sequence = nextCompletion(context);
    if (!sequence) {
      co_return;
    }

    // Shown on the output asked for, which a flush, resize or blank also changes. A blanked output
    // stays blank until Output.blank says otherwise, and an unlit one dark until it is lit.
    auto shownLock = co_await device_.display.lock();
    auto output = context.params().getOutput();
    if (output >= device_.scanouts.size()) {
      context_.finish(sequence);
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }
    auto &screen = *device_.scanouts[output];
    if (screen.blanked || !screen.lit) {
      context_.finish(sequence);
      context.fail(desktop::SystemCallError::kNotReady);
      co_return;
    }
    // Unfenced: the pixels are finished before present is called, and the host shows the blob
    // before it answers. UTM's QEMU also compares a global fence's ID with only the low 32 bits of
    // the one it signals, so a fence carrying the context in its high half would never retire.
    // The flush is what draws the new scanout.
    InFlight counted(context_);
    Commands commands(device_);
    auto &command =
        commands.as<desktop::virtiogpu::SetScanoutBlob>(desktop::virtiogpu::kCmdSetScanoutBlob);
    command.header.contextId = context_.id;
    command.rect = {0, 0, width, height};
    command.scanoutId = screen.index;
    command.resourceId = id_;
    command.width = width;
    command.height = height;
    command.format = context.params().getFormat();
    command.strides[0] = stride;
    command.offsets[0] = offset;
    auto shown = co_await commands.send(sizeof(command), sizeof(desktop::virtiogpu::Header));
    if (shown) {
      screen.shownBlob = id_;
      screen.showing.imageShown(&context_);
      auto &flushed =
          commands.as<desktop::virtiogpu::ResourceFlush>(desktop::virtiogpu::kCmdResourceFlush);
      flushed.rect = {0, 0, width, height};
      flushed.resourceId = id_;
      shown = co_await commands.send(sizeof(flushed), sizeof(desktop::virtiogpu::Header));
    }
    context_.finish(sequence);
    if (!shown) {
      context.fail(desktop::SystemCallError::kUnexpected);
      co_return;
    }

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

    // After any map, unmap or present of this resource finishes.
    auto held = co_await lock_.lock();
    auto okay = co_await unmapResource();
    {
      InFlight counted(context_);
      Commands commands(device_);

      // Off the screen before the host lets it go.
      auto &screen = *device_.scanouts.front();
      if (screen.shownBlob == id_) {
        auto shownLock = co_await device_.display.lock();
        if (screen.shownBlob == id_) {
          okay = (co_await leaveBlob(commands, screen, true)) && okay;
        }
      }

      auto &detached = commands.as<desktop::virtiogpu::ContextResource>(
          desktop::virtiogpu::kCmdContextDetachResource);
      detached.header.contextId = context_.id;
      detached.resourceId = id_;
      okay = (co_await commands.send(sizeof(detached), sizeof(desktop::virtiogpu::Header))) && okay;

      auto &released =
          commands.as<desktop::virtiogpu::ResourceUnref>(desktop::virtiogpu::kCmdResourceUnref);
      released.resourceId = id_;
      okay = (co_await commands.send(sizeof(released), sizeof(desktop::virtiogpu::Header))) && okay;
    }

    closed_ = true;
    closing_ = false;
    co_return okay;
  }

  // Drops the servers of channels whose callers have gone and that are answering nothing, which
  // closes those channels.
  void reapServers() {
    std::erase_if(servers_, [](const Served &served) {
      return served.server->finished() && served.server->idle();
    });
  }

  // Closed, and answering nothing, so destroying it touches nothing still running. It may still be
  // served on channels, which destroying it closes.
  bool quiet() const {
    return closed_ && !closing_ &&
           std::all_of(servers_.begin(), servers_.end(),
                       [](const Served &served) { return served.server->idle(); });
  }

  // Quiet, and served on no channel, so nothing can reach it.
  bool unreachable() const { return quiet() && servers_.empty(); }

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
    context_.pending.push_back(sequence);
    return sequence;
  }

  desktop::base::Async<bool> unmapResource() {
    if (!mapped_) {
      co_return true;
    }

    // Revocation is synchronous and precedes the device command. Even if UNMAP fails, no process
    // can retain access, and the range stays quarantined rather than being reassigned.
    if (mappedView_.valid()) {
      mappedView_.revoke();
    }
    mappedView_ = {};

    InFlight counted(context_);
    Commands commands(device_);
    auto &command = commands.as<desktop::virtiogpu::ResourceUnmapBlob>(
        desktop::virtiogpu::kCmdResourceUnmapBlob);
    command.header.contextId = context_.id;
    command.resourceId = id_;
    auto unmapped = co_await commands.send(sizeof(command), sizeof(desktop::virtiogpu::Header));

    if (unmapped) {
      releaseAperture(device_, mappedOffset_, size_);
    }
    mapped_ = false;
    co_return unmapped;
  }

  desktop::base::Task closeDetached() {
    (void)co_await close();
    device_.requestReap();
  }

  // Whether the channel a call arrived on may present.
  bool presentsFor(const desktop::base::rpc::ReplyTarget &target) const {
    return std::any_of(servers_.begin(), servers_.end(), [&target](const auto &served) {
      return (&served.server->transport() == target.server) && served.presents;
    });
  }

  struct Served {
    std::unique_ptr<desktop::rpc::GpuResource::Server> server;
    // The object ID of the end served, which Gpu.adopt finds the resource by.
    uint64_t channel;
    bool presents;
  };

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

  // Held by map, unmap, present and close, each of which reads and changes the mapping across a
  // command's round trip.
  desktop::base::AsyncMutex lock_{executor_};
  bool closing_ = false;
  bool closed_ = false;
  unsigned channels_ = 0;
  std::vector<Served> servers_;
};

class GpuContextService : public desktop::rpc::GpuContext::Service {
public:
  // `progress` is this context's progress page, mapped into this process at `mapping`.
  GpuContextService(desktop::base::Executor &executor, BoundDevice &device, uint32_t id,
                    uint32_t timelines, bool presents, desktop::base::Pageset progress,
                    desktop::base::Vmar mapping)
      : executor_(executor), device_(device), state_(executor, id, timelines),
        progressPages_(std::move(progress)), progressMapping_(std::move(mapping)) {
    state_.progress = reinterpret_cast<desktop_gpu_progress *>(progressMapping_.start());
    state_.presents = presents;
  }

  // A resource is used only by the context that made it. Sharing a channel to it lets another
  // connection present it, but not name it in another context's commands.
  desktop::base::rpc::Handled attach(AttachContext context) override {
    context.fail(desktop::SystemCallError::kNoCall);
    co_return;
  }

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

    auto counted = std::make_unique<InFlight>(state_);
    Commands commands(device_);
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
    counted.reset();

    if (!okay) {
      context.fail(desktop::SystemCallError::kUnexpected);
      co_return;
    }

    auto resource = std::make_unique<GpuResourceService>(executor_, device_, state_, id, flags,
                                                         context.params().getBlobId(), size);
    resource->serve(std::move(pair.first), state_.presents);
    resources_.push_back(std::move(resource));

    context.handles.resource = std::move(pair.second);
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
      if ((dependency >> 32 != state_.id) || !state_.completed(static_cast<uint32_t>(dependency))) {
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
    state_.pending.push_back(sequence);

    // The host holds its answer until the GPU work on this timeline completes, so the caller is
    // answered once the command is queued, and the progress page reports completion. Other
    // commands, including this context's on other timelines, proceed meanwhile in their own slots.
    InFlight counted(state_);
    Commands commands(device_, sizeof(desktop::virtiogpu::Submit3d) + data.size());
    auto &submitted = commands.as<desktop::virtiogpu::Submit3d>(desktop::virtiogpu::kCmdSubmit3d);
    submitted.header.flags = desktop::virtiogpu::kFlagFence | desktop::virtiogpu::kFlagRingIndex;
    submitted.header.fenceId = completion;
    submitted.header.contextId = state_.id;
    submitted.header.ringIndex = timeline;
    submitted.size = static_cast<uint32_t>(data.size());
    __builtin_memcpy(&submitted + 1, data.begin(), data.size());

    if (!co_await commands.begin(sizeof(submitted) + data.size(),
                                 sizeof(desktop::virtiogpu::Header))) {
      state_.finish(sequence);
      context.fail(desktop::SystemCallError::kUnexpected);
      co_return;
    }

    context.results().setCompletion(completion);
    context.reply();

    auto okay = co_await commands.end();
    if (okay) {
      const auto &answer = *reinterpret_cast<const desktop::virtiogpu::Header *>(commands.answer());
      okay = (answer.flags & desktop::virtiogpu::kFlagFence) && (answer.fenceId == completion);
    }

    state_.finish(sequence);
    if (okay) {
      state_.publish(timeline, sequence);
    } else {
      desktop::base::logError("%s lost GPU context %u: submission %u on timeline %u failed.",
                              device_.name.c_str(), state_.id, sequence, timeline);
      state_.lose();
    }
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

    // Requests already under way finish first; closing refuses new ones.
    while (state_.inFlight) {
      co_await state_.idle;
    }

    auto okay = true;
    for (auto &resource : resources_) {
      okay = (co_await resource->close()) && okay;
    }

    Commands commands(device_);
    auto &destroyed =
        commands.as<desktop::virtiogpu::ContextDestroy>(desktop::virtiogpu::kCmdContextDestroy);
    destroyed.header.contextId = state_.id;
    okay = (co_await commands.send(sizeof(destroyed), sizeof(desktop::virtiogpu::Header))) && okay;

    state_.closed = true;
    state_.closing = false;
    co_return okay;
  }

  // Drops the resources nothing can reach any more, and the ended channels of the rest. Not while
  // closing, which walks the resources across its waits.
  void reap() {
    if (state_.closing) {
      return;
    }
    for (auto &resource : resources_) {
      resource->reapServers();
    }
    std::erase_if(resources_, [](const std::unique_ptr<GpuResourceService> &resource) {
      return resource->unreachable();
    });
  }

  // Closed, and nothing of it answering, so destroying it, and its resources with it, touches
  // nothing still running.
  bool quiet() const {
    return state_.closed && !state_.closing &&
           std::all_of(resources_.begin(), resources_.end(),
                       [](const std::unique_ptr<GpuResourceService> &resource) {
                         return resource->quiet();
                       });
  }

private:
  desktop::base::Task closeDetached() {
    (void)co_await close();
    device_.requestReap();
  }

  desktop::base::Executor &executor_;
  BoundDevice &device_;
  GpuContextState state_;
  desktop::base::Pageset progressPages_;
  desktop::base::Vmar progressMapping_;
  std::vector<std::unique_ptr<GpuResourceService>> resources_;
};

// One caller's Gpu connection: through the display's accelerator, whose contexts' resources may be
// presented, or through the gpu device, whose may not.
class GpuService : public desktop::rpc::Gpu::Service {
public:
  GpuService(desktop::base::Executor &executor, BoundDevice &device, bool presents)
      : executor_(executor), device_(device), presents_(presents) {}

  desktop::base::rpc::Handled capabilities(CapabilitiesContext context) override {
    if (closed_ || !device_.accelerated) {
      context.fail(desktop::SystemCallError::kCanceled);
      co_return;
    }
    context.results().setDevice(device_.name);
    context.results().setProtocol(::GpuProtocol::VENUS);
    context.results().setCapsetVersion(device_.capsetVersion);
    context.results().setCapset(
        capnp::Data::Reader(device_.venusCapset.data(), device_.venusCapset.size()));
    context.results().setApertureSize(device_.apertureSize);
    context.results().setBlobAlignment(device_.blobAlignment);
    context.results().setMaxTimelines(DESKTOP_GPU_MAX_TIMELINES);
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
    if (!timelines || (timelines > DESKTOP_GPU_MAX_TIMELINES) || (name.size() > 63)) {
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }
    // Required as Gpu.createContext says, though nothing this driver allocates for a context comes
    // from the machine's memory but its progress page.
    desktop::base::Process payer(context.paramHandles.payer.take());
    if (!payer.valid() || !desktop::hasRights(payer.info().rights.as<desktop::ProcessRights>(),
                                              desktop::ProcessRights::kCharge)) {
      context.fail(desktop::SystemCallError::kAccessDenied);
      co_return;
    }

    auto pair = desktop::base::Channel::create();
    auto id = device_.nextContextId++;
    if (!id) {
      context.fail(desktop::SystemCallError::kOutOfBounds);
      co_return;
    }

    // The progress page: written here, and read-only to the client. Made first, so failing to
    // make it leaves no context on the device.
    desktop::base::Pageset progress;
    desktop::base::Vmar mapping;
    desktop::PagesetHandle shared;
    try {
      progress = desktop::base::PagesetRef::create(kPageSize);
      progress.alloc(0, kPageSize);
      mapping = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, kPageSize);
      auto *page = reinterpret_cast<void *>(
          mapping.map(progress, kPageSize, desktop::MemoryPermissions::kReadWrite,
                      desktop::MemoryCache::kWriteBack, 0, mapping.start()));
      __builtin_memset(page, 0, kPageSize);
      shared = progress
                   .duplicate(desktop::PagesetRights::kTransfer | desktop::PagesetRights::kRead |
                              desktop::PagesetRights::kObserve)
                   .release();
    } catch (const std::exception &thrown) {
      desktop::base::logError("Could not make a progress page for GPU context %u: %s.", id,
                              thrown.what());
      context.fail(desktop::SystemCallError::kNoMemory);
      co_return;
    }

    Commands commands(device_);
    auto &created =
        commands.as<desktop::virtiogpu::ContextCreate>(desktop::virtiogpu::kCmdContextCreate);
    created.header.contextId = id;
    created.nameLength = static_cast<uint32_t>(name.size());
    created.initialization = desktop::virtiogpu::kCapsetVenus;
    __builtin_memcpy(created.name, name.begin(), name.size());
    auto okay = co_await commands.send(sizeof(created), sizeof(desktop::virtiogpu::Header));

    if (!okay) {
      context.fail(desktop::SystemCallError::kUnexpected);
      co_return;
    }

    auto service = std::make_unique<GpuContextService>(executor_, device_, id, timelines, presents_,
                                                       std::move(progress), std::move(mapping));
    auto server = std::make_unique<desktop::rpc::GpuContext::Server>(
        executor_, std::move(pair.first), *service);
    server->onEnded([](void *opaque) { static_cast<GpuContextService *>(opaque)->scheduleClose(); },
                    service.get());
    server->start();
    contexts_.push_back({std::move(service), std::move(server)});

    context.handles.context = std::move(pair.second);
    context.handles.progress = desktop::base::Pageset(shared);
    context.reply();
    co_return;
  }

  // The channel given leads to one of this driver's resources if its far end is one a resource is
  // served on. Any connection's resources are found, so a client can adopt through the display's
  // connection what it drew through the gpu device's. The resource stays its maker's context's.
  desktop::base::rpc::Handled adopt(AdoptContext context) override {
    auto given = context.paramHandles.resource.take();
    uint64_t peer = 0;
    try {
      peer = given.valid() ? given.peerId() : 0;
    } catch (const std::exception &) {
    }

    auto found = std::find_if(device_.resources.begin(), device_.resources.end(),
                              [peer](const auto *resource) { return resource->serves(peer); });
    if (closed_ || !peer || (found == device_.resources.end())) {
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }

    // Served on the new channel before the given one closes, which would release the resource if
    // it were its last.
    auto pair = desktop::base::Channel::create();
    (*found)->serve(std::move(pair.first), presents_);
    context.handles.resource = std::move(pair.second);
    context.reply();
    co_return;
  }

  void scheduleClose() {
    if (!closing_ && !closed_) {
      executor_.spawn(closeDetached());
    }
  }

  // Drops the contexts that have closed and that nothing is answering, and reaps the rest. Not
  // while closing, which walks the contexts across its waits.
  void reap() {
    if (closing_) {
      return;
    }
    for (auto &context : contexts_) {
      context.service->reap();
    }
    std::erase_if(contexts_, [](const ContextEntry &context) {
      return context.server->finished() && context.server->idle() && context.service->quiet();
    });
  }

  // Closed, and nothing of it answering, so destroying it touches nothing still running.
  bool quiet() const {
    return closed_ && !closing_ &&
           std::all_of(contexts_.begin(), contexts_.end(), [](const ContextEntry &context) {
             return context.server->idle() && context.service->quiet();
           });
  }

private:
  desktop::base::Task closeDetached() {
    closing_ = true;
    for (auto &context : contexts_) {
      (void)co_await context.service->close();
    }
    closed_ = true;
    closing_ = false;
    device_.requestReap();
  }

  struct ContextEntry {
    std::unique_ptr<GpuContextService> service;
    std::unique_ptr<desktop::rpc::GpuContext::Server> server;
  };

  desktop::base::Executor &executor_;
  BoundDevice &device_;
  const bool presents_;
  std::vector<ContextEntry> contexts_;
  bool closing_ = false;
  bool closed_ = false;
};

// The service a caller gets when it opens a display.
// One scanout as an output: its framebuffer, transferred and flushed to the host a rectangle at a
// time. See drivers/display.capnp.
class OutputService : public desktop::rpc::Output::Service {
public:
  OutputService(BoundDevice &device, Scanout &scanout)
      : device_(device), scanout_(scanout),
        channels_([this](const desktop::base::rpc::Server &caller) { forget(caller); }) {
    pipeline_.reserve(kFlushPipeline);
    for (size_t index = 0; index < kFlushPipeline; ++index) {
      pipeline_.emplace_back(device);
    }
  }

  void serve(desktop::base::Executor &executor, desktop::base::Channel channel) {
    channels_.serve(executor, std::move(channel), *this);
  }

  desktop::base::rpc::Handled mode(ModeContext context) override {
    answer(context);
    co_return;
  }

  desktop::base::rpc::Handled watch(WatchContext context) override {
    // A caller that is behind is answered immediately. Uses the generation rather than a
    // subscription, since one service instance serves every caller and has nowhere to record what
    // each was told; a call waiting forever for that reason would leave a terminal never learning
    // its current size.
    if (context.params().getSince() != scanout_.generation) {
      answer(context);
      co_return;
    }

    // Keeping the context keeps the call pending, as a terminal keeps a read.
    watchers_.push_back(std::move(context));
    co_return;
  }

  // Called once the device shows a changed mode and the display is unlocked, so a caller drawing
  // immediately does not wait for the change. Answers the calls waiting for another generation.
  void changed() {
    auto waiting = std::move(watchers_);
    watchers_.clear();
    for (auto &context : waiting) {
      if (context.params().getSince() != scanout_.generation) {
        answer(context);
      } else {
        watchers_.push_back(std::move(context));
      }
    }
  }

  desktop::base::rpc::Handled frame(FrameContext context) override {
    if (!scanout_.pixels) {
      auto held = co_await device_.display.lock();
      if (!allocateFrame(device_, scanout_)) {
        context.fail(desktop::SystemCallError::kNoMemory);
        co_return;
      }
    }

    // A duplicate handle to the output's one framebuffer pageset, per caller. Two programs mapping
    // it write to the same screen.
    desktop::PagesetHandle copy;
    auto duplicated = desktop::base::handleDuplicate(
        scanout_.frame.handle(),
        desktop::PagesetRights::kTransfer | desktop::PagesetRights::kRead |
            desktop::PagesetRights::kWrite | desktop::PagesetRights::kObserve,
        &copy);

    if (duplicated != desktop::SystemCallError::kSuccess) {
      context.fail(duplicated);
      co_return;
    }

    context.handles.pages = desktop::base::Pageset(copy);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled flush(FlushContext context) override {
    // Waits for a resize or another flush rather than refusing. GPU commands do not take this lock,
    // so the wait is at most a resize's few round trips. Taken before clipping, since the clip uses
    // the mode, which a resize changes.
    auto held = co_await device_.display.lock();

    // Clipped rather than rejected, so a caller that rounded outward need not be exact.
    std::vector<desktop::virtiogpu::Rect> rectangles;
    for (auto rectangle : context.params().getRectangles()) {
      auto x = rectangle.getX();
      auto y = rectangle.getY();
      if ((x >= scanout_.width) || (y >= scanout_.height)) {
        continue;
      }

      auto width = std::min(rectangle.getWidth(), scanout_.width - x);
      auto height = std::min(rectangle.getHeight(), scanout_.height - y);
      if (width && height) {
        rectangles.push_back({x, y, width, height});
      }
    }

    // Blanked, the scanout names no resource, and unlit there is none; unblanking and lighting
    // transfer everything.
    if (rectangles.empty() || scanout_.blanked || !scanout_.lit) {
      context.reply();
      co_return;
    }

    // A presented blob gives way to the framebuffer, as a flip back to it would on other displays.
    if (!co_await leaveBlob(pipeline_.front(), scanout_, false) ||
        !co_await show(pipeline_, scanout_, rectangles)) {
      context.fail(desktop::SystemCallError::kUnexpected);
      co_return;
    }
    scanout_.showing.flushed(context.replyTarget().server);

    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled showing(ShowingContext context) override {
    scanout_.showing.watch(std::move(context));
    co_return;
  }

  // Blanking points the scanout at no resource, which the host shows as no signal. Unblanking
  // points it back at the framebuffer, even from a blob shown before, and transfers the whole of
  // it, since flushes meanwhile sent nothing. Unlit, only the state is kept, for when it is lit.
  desktop::base::rpc::Handled blank(BlankContext context) override {
    auto held = co_await device_.display.lock();
    auto blanked = context.params().getBlanked();
    if (blanked == scanout_.blanked) {
      context.reply();
      co_return;
    }

    if (scanout_.lit) {
      auto &set =
          pipeline_.front().as<desktop::virtiogpu::SetScanout>(desktop::virtiogpu::kCmdSetScanout);
      set.rect = blanked ? desktop::virtiogpu::Rect{}
                         : desktop::virtiogpu::Rect{0, 0, scanout_.width, scanout_.height};
      set.scanoutId = scanout_.index;
      set.resourceId = blanked ? kNoResource : scanout_.resourceId;

      if (!co_await pipeline_.front().send(sizeof(set), sizeof(desktop::virtiogpu::Header)) ||
          (!blanked && !co_await showAll(pipeline_.front(), scanout_))) {
        context.fail(desktop::SystemCallError::kUnexpected);
        co_return;
      }
    }

    scanout_.blanked = blanked;
    if (scanout_.shownBlob != kNoResource) {
      scanout_.shownBlob = kNoResource;
      scanout_.showing.framebufferShown();
    }
    context.reply();
    co_return;
  }

  // virtio-gpu has no backlight.
  desktop::base::rpc::Handled brightness(BrightnessContext context) override {
    context.fail(desktop::SystemCallError::kNoCall);
    co_return;
  }

  desktop::base::rpc::Handled setBrightness(SetBrightnessContext context) override {
    context.fail(desktop::SystemCallError::kNoCall);
    co_return;
  }

  // The compositor draws the cursor here, whichever way it composes.
  desktop::base::rpc::Handled setCursor(SetCursorContext context) override {
    context.fail(desktop::SystemCallError::kNoCall);
    co_return;
  }

  desktop::base::rpc::Handled moveCursor(MoveCursorContext context) override {
    context.fail(desktop::SystemCallError::kNoCall);
    co_return;
  }

  // The host shows the scanout as it is.
  desktop::base::rpc::Handled setColor(SetColorContext context) override {
    context.fail(desktop::SystemCallError::kNoCall);
    co_return;
  }

private:
  template <typename Context> void answer(Context &context) {
    context.results().setWidth(scanout_.width);
    context.results().setHeight(scanout_.height);
    context.results().setStride(scanout_.stride);
    context.results().setGeneration(scanout_.generation);
    context.reply();
  }

  // `caller`'s channel has ended: drops the calls it left waiting.
  void forget(const desktop::base::rpc::Server &caller) {
    std::erase_if(watchers_, [&caller](const WatchContext &context) {
      return context.replyTarget().server == &caller;
    });
    scanout_.showing.forget(&caller);
  }

  BoundDevice &device_;
  Scanout &scanout_;

  // Where a flush builds its commands, and blanking its own one at a time. Both hold the display
  // lock, so they never use these at once.
  std::vector<Commands> pipeline_;
  std::vector<WatchContext> watchers_;
  desktop::display::OutputChannels channels_;
};

// The device's scanouts as a display's outputs, and its GPU where it has one. Every output can be
// lit at the size its host gives it, and any of them together.
class VirtioDisplay : public desktop::rpc::Display::Service {
public:
  VirtioDisplay(desktop::base::Executor &executor, BoundDevice &device)
      : executor_(executor), device_(device) {
    for (auto &scanout : device.scanouts) {
      outputs_.push_back(std::make_unique<OutputService>(device, *scanout));
    }
    device_.reapGpu = [](void *state) { static_cast<VirtioDisplay *>(state)->scheduleReap(); };
    device_.reapGpuState = this;
  }

  ~VirtioDisplay() override {
    device_.reapGpu = nullptr;
    device_.reapGpuState = nullptr;
  }

  desktop::base::rpc::Handled outputs(OutputsContext context) override {
    if (context.params().getSince() != device_.outputsGeneration) {
      describe(context);
    } else {
      waiting_.push_back(std::move(context));
    }
    co_return;
  }

  desktop::base::rpc::Handled output(OutputContext context) override {
    auto identifier = context.params().getIdentifier();
    if (identifier >= outputs_.size()) {
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }
    auto pair = desktop::base::Channel::create();
    outputs_[identifier]->serve(executor_, std::move(pair.first));
    context.handles.output = std::move(pair.second);
    context.reply();
    co_return;
  }

  // Checked whole before anything changes. Outputs are put out before others are lit, so a
  // framebuffer resource is never held for one going dark while another is made.
  desktop::base::rpc::Handled configure(ConfigureContext context) override {
    auto settings = context.params().getOutputs();
    auto okay = true;
    auto changed = false;
    {
      auto held = co_await device_.display.lock();
      std::vector<bool> named(device_.scanouts.size());
      for (auto setting : settings) {
        auto identifier = setting.getIdentifier();
        if ((identifier >= device_.scanouts.size()) || named[identifier]) {
          context.fail(desktop::SystemCallError::kInvalid);
          co_return;
        }
        named[identifier] = true;
        const auto &scanout = *device_.scanouts[identifier];
        auto mode = setting.getMode();
        if (setting.getLit() &&
            (!scanout.connected || (mode.getWidth() != scanout.reportedWidth) ||
             (mode.getHeight() != scanout.reportedHeight) || mode.getRefreshMillihertz())) {
          context.fail(desktop::SystemCallError::kInvalid);
          co_return;
        }
      }

      Commands commands(device_, kRequestExtent);
      for (auto lighting : {false, true}) {
        for (auto setting : settings) {
          auto &scanout = *device_.scanouts[setting.getIdentifier()];
          if (setting.getLit() != lighting) {
            continue;
          }
          if (!lighting && scanout.lit) {
            okay = co_await unlight(commands, scanout) && okay;
            changed = true;
          } else if (lighting && (!scanout.lit || (scanout.width != scanout.reportedWidth) ||
                                  (scanout.height != scanout.reportedHeight))) {
            okay = co_await light(commands, device_, scanout) && okay;
            changed = true;
          }
        }
      }
    }

    if (changed) {
      this->changed();
    }
    if (!okay) {
      context.fail(desktop::SystemCallError::kUnexpected);
      co_return;
    }
    context.reply();
    co_return;
  }

  // What the outputs describe has changed, by the host or configure: a new generation, answered to
  // every caller waiting on Display.outputs, and each output's waiting Output.watch calls answered
  // if its mode moved.
  void changed() {
    ++device_.outputsGeneration;
    auto waiting = std::move(waiting_);
    waiting_.clear();
    for (auto &context : waiting) {
      describe(context);
    }
    for (auto &output : outputs_) {
      output->changed();
    }
  }

  desktop::base::rpc::Handled accelerator(AcceleratorContext context) override {
    if (!device_.accelerated) {
      context.fail(desktop::SystemCallError::kNoCall);
      co_return;
    }

    auto pair = desktop::base::Channel::create();
    serveGpu(std::move(pair.first), true);
    context.handles.gpu = std::move(pair.second);
    context.reply();
    co_return;
  }

  // Serves Gpu on `channel`, for the accelerator if `presents` and for the gpu device otherwise.
  void serveGpu(desktop::base::Channel channel, bool presents) {
    auto service = std::make_unique<GpuService>(executor_, device_, presents);
    auto server =
        std::make_unique<desktop::rpc::Gpu::Server>(executor_, std::move(channel), *service);
    server->onEnded([](void *opaque) { static_cast<GpuService *>(opaque)->scheduleClose(); },
                    service.get());
    server->start();
    gpuCallers_.push_back({std::move(service), std::move(server)});

    // A call still being answered when an earlier reap ran keeps what it used until a later one,
    // and nothing asks for one when the call finishes, so each connection asks.
    scheduleReap();
  }

private:
  template <typename Context> void describe(Context &context) {
    context.results().setGeneration(device_.outputsGeneration);
    auto described = context.results().initOutputs(static_cast<unsigned>(device_.scanouts.size()));
    for (size_t index = 0; index < device_.scanouts.size(); ++index) {
      const auto &scanout = *device_.scanouts[index];
      auto output = described[static_cast<unsigned>(index)];
      output.setIdentifier(scanout.index);
      auto connector = "Virtual " + std::to_string(scanout.index + 1);
      output.setConnector(connector.c_str());
      output.setConnected(scanout.connected);
      output.setEmulated(true);
      if (!scanout.edid.empty()) {
        output.setEdid(capnp::Data::Reader(scanout.edid.data(), scanout.edid.size()));
      }
      if (scanout.connected) {
        desktop::display::setMode(output.initModes(1)[0], scanout.reportedWidth,
                                  scanout.reportedHeight, 0);
      }
      output.setLit(scanout.lit);
      desktop::display::setMode(output.initMode(), scanout.width, scanout.height, 0);
    }
    context.reply();
  }

  desktop::base::Executor &executor_;
  BoundDevice &device_;
  std::vector<std::unique_ptr<OutputService>> outputs_;
  std::vector<OutputsContext> waiting_;

  // Queued rather than run where it is asked for, which can be inside a server's loop or a call on
  // what it would destroy.
  void scheduleReap() {
    if (!reaping_) {
      reaping_ = true;
      executor_.spawn(reapGpu());
    }
  }

  // Destroys the Gpu connections, contexts and resources that have closed and that nothing is
  // answering, which closes their channels.
  desktop::base::Task reapGpu() {
    reaping_ = false;
    for (auto &caller : gpuCallers_) {
      caller.service->reap();
    }
    std::erase_if(gpuCallers_, [](const GpuCaller &caller) {
      return caller.server->finished() && caller.server->idle() && caller.service->quiet();
    });
    co_return;
  }

  struct GpuCaller {
    std::unique_ptr<GpuService> service;
    std::unique_ptr<desktop::rpc::Gpu::Server> server;
  };
  std::vector<GpuCaller> gpuCallers_;
  bool reaping_ = false;
};

namespace {

// What Display.outputs says of a scanout, to tell whether a configuration change changed any of it.
struct Described {
  bool connected;
  uint32_t reportedWidth;
  uint32_t reportedHeight;
  std::vector<uint8_t> edid;
  bool lit;
  uint32_t width;
  uint32_t height;

  explicit Described(const Scanout &scanout)
      : connected(scanout.connected), reportedWidth(scanout.reportedWidth),
        reportedHeight(scanout.reportedHeight), edid(scanout.edid), lit(scanout.lit),
        width(scanout.width), height(scanout.height) {}

  bool operator==(const Described &) const = default;
};

// Follows the host's outputs: a lit output whose host stops showing it is put out, and one shown at
// another size is reshaped to it, as a monitor's preferred mode would be. Lighting an output the
// host shows again is the caller's.
//
// A window being dragged produces a stream of changes, so the sizes are read after the wait rather
// than carried by it: the event only says something changed, and the current sizes are whatever the
// device reports when asked.
desktop::base::Task resizer(desktop::base::Executor &executor, BoundDevice &device,
                            VirtioDisplay &service) {
  Commands commands(device, kRequestExtent);

  for (;;) {
    while (!device.changed) {
      co_await device.changes;
    }

    device.changed = false;
    auto moved = false;

    // Unlocked before notifying anyone, so a terminal repainting as soon as it hears does not wait.
    {
      auto held = co_await device.display.lock();
      std::vector<Described> before;
      for (const auto &scanout : device.scanouts) {
        before.emplace_back(*scanout);
      }
      if (co_await readDisplays(commands, device)) {
        for (auto &scanout : device.scanouts) {
          if (scanout->lit && !scanout->connected) {
            (void)co_await unlight(commands, *scanout);
            desktop::base::logInfo("%s's output %u is no longer shown.", device.name.c_str(),
                                   scanout->index);
          } else if (scanout->lit && ((scanout->width != scanout->reportedWidth) ||
                                      (scanout->height != scanout->reportedHeight))) {
            if (co_await reshape(commands, device, *scanout, scanout->reportedWidth,
                                 scanout->reportedHeight)) {
              desktop::base::logInfo("%s's output %u is now %ux%u.", device.name.c_str(),
                                     scanout->index, scanout->width, scanout->height);
            }
          }
        }
      }
      for (size_t index = 0; index < device.scanouts.size(); ++index) {
        moved = moved || !(Described(*device.scanouts[index]) == before[index]);
      }
    }

    if (moved) {
      service.changed();
    }
  }
}
} // namespace

// The manager's side: one server per connecting caller, speaking Display for display/N and Gpu for
// the gpu/N an accelerated device also presents.
class DeviceServer : public desktop::rpc::DeviceProvider::Service {
public:
  DeviceServer(desktop::base::Executor &executor, BoundDevice &device)
      : executor_(executor), device_(device), display_(executor, device) {}

  desktop::base::rpc::Handled connect(ConnectContext context) override {
    if (std::string_view(context.params().getClass().cStr()) == "gpu") {
      if (!device_.accelerated) {
        context.fail(desktop::SystemCallError::kNotFound);
        co_return;
      }
      display_.serveGpu(context.paramHandles.client.take(), false);
      context.reply();
      co_return;
    }

    auto server = std::make_unique<desktop::rpc::Display::Server>(
        executor_, context.paramHandles.client.take(), display_);
    server->start();
    device_.callers.push_back(std::move(server));

    context.reply();
    co_return;
  }

  // Waits out the commands the device has and resets it. A device running Venus contexts refuses:
  // their state is on the host, which the reset discards, and nothing here could recreate it.
  desktop::base::rpc::Handled suspend(SuspendContext context) override {
    if (device_.accelerated) {
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }

    device_.suspended = true;
    auto held = [this] {
      for (const auto &slot : device_.slots) {
        if (slot.held) {
          return true;
        }
      }
      return false;
    };
    while (held()) {
      co_await device_.released;
    }

    device_.transport->reset();
    context.reply();
    co_return;
  }

  // Sets the device up again and puts the picture back before letting held commands through, so
  // the first flush after waking finds its resource.
  desktop::base::rpc::Handled resume(ResumeContext context) override {
    auto restored = configure(device_) && co_await restore(device_);
    device_.suspended = false;
    device_.resumed.notify();
    if (!restored) {
      desktop::base::logError("%s did not start again after waking.", device_.name.c_str());
      context.fail(desktop::SystemCallError::kUnexpected);
      co_return;
    }

    context.reply();
    co_return;
  }

  // The single service behind all of this device's callers, which the resize task notifies.
  VirtioDisplay &display() { return display_; }

private:
  desktop::base::Executor &executor_;
  BoundDevice &device_;
  VirtioDisplay display_;
};

class VirtioGpu : public desktop::rpc::DriverProvider::Service {
public:
  explicit VirtioGpu(desktop::base::Executor &executor) : executor_(executor) {}

  desktop::base::rpc::Handled bind(BindContext context) override {
    auto description = context.params().getDevice();
    std::string name = description.getName().cStr();
    desktop::base::Channel transport = context.paramHandles.transport.take();

    // Claimed first, so every exit path closes them; a decline leaves nothing behind.
    auto device = std::make_unique<BoundDevice>(executor_);
    device->name = name;
    device->registers = desktop::base::Pageset(context.paramHandles.registers.release());
    device->interrupt = context.paramHandles.interrupt.take();
    device->dma = desktop::base::Pageset(context.paramHandles.dma.release());
    device->access = context.paramHandles.access.take();
    desktop::base::Channel told = context.paramHandles.manager.take();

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
          // An empty transport is normal, not a fault: the virt board publishes 32 regardless of
          // what is attached.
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
      // The register window holding the host-visible aperture, and where in it the aperture starts.
      unsigned apertureIndex = 0;
      uint64_t apertureStart = 0;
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
            apertureIndex = index;
            apertureStart = shared->offset;
            device->apertureSize = shared->length;
          } else {
            desktop::base::logWarning("%s has an invalid host-visible shared-memory aperture.",
                                      name.c_str());
          }
        }
      }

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

          device->regions.emplace_back(response.handles.pages.release());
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

      // Kept rather than mapped: the aperture is only ever lent a blob at a time.
      if (device->apertureSize) {
        auto request = manager.regionRequest();
        request.setIndex(apertureIndex);
        auto response = co_await request.send();
        if (response.ok()) {
          device->aperturePages = desktop::base::Pageset(response.handles.pages.release());
          device->apertureOffset = response.results().getOffset() + apertureStart;
        } else {
          desktop::base::logWarning("%s's host-visible aperture could not be reached.",
                                    name.c_str());
          device->apertureSize = 0;
        }
      }

      if (!device->pci.attach(device->bars, reason)) {
        desktop::base::logDebug("Declining %s: %s.", name.c_str(), reason);
        context.fail(desktop::SystemCallError::kNotFound);
        co_return;
      }

      device->transport = &device->pci;
      device->onPci = true;

      // For a PCI function, the interrupt is a message it sends rather than a wire it asserts.
      try {
        device->interrupt = desktop::base::InterruptRef::createMessage(
            device->access, device->messageAddress, device->messageData);
      } catch (const std::exception &thrown) {
        desktop::base::logDebug("Declining %s: it has no interrupt (%s).", name.c_str(),
                                thrown.what());
        context.fail(desktop::SystemCallError::kNotFound);
        co_return;
      }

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

    // The pump must be running before any command, since every command waits on it. From here it
    // holds a reference to the device that outlives this call, so a failure below keeps the device
    // rather than freeing it under a coroutine. Either way the manager is told nothing is bound.
    auto &running = *device;
    devices_.push_back(std::move(device));
    executor_.spawn(pump(executor_, running));

    if (running.accelerated && !(co_await discoverVenus(executor_, running))) {
      running.accelerated = false;
      running.apertureFree.clear();
      running.venusCapset.clear();
    }

    // Above is device setup; below is the display setup, which needs the queue start() built. A
    // failure here leaves a device that answers nothing rather than one that answers wrongly.
    if (!co_await present(running)) {
      running.transport->fail();
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }

    auto pair = desktop::base::Channel::create();

    servers_.push_back(std::make_unique<DeviceServer>(executor_, running));
    running.providerServer = std::make_unique<desktop::rpc::DeviceProvider::Server>(
        executor_, std::move(pair.first), *servers_.back());
    running.providerServer->start();

    // After the service exists, since a resize must be reported to it.
    executor_.spawn(resizer(executor_, running, servers_.back()->display()));

    const auto &first = *running.scanouts.front();
    desktop::base::logInfo(
        "Took %s: %zu output%s, the first %ux%u in a %ux%u framebuffer of %llu "
        "bytes in %llu physical runs, interrupt %u.",
        name.c_str(), running.scanouts.size(), running.scanouts.size() == 1 ? "" : "s", first.width,
        first.height, kMaxWidth, kMaxHeight, static_cast<unsigned long long>(kFrameSize),
        static_cast<unsigned long long>(first.runs.size()), description.getInterruptNumber());

    if (running.accelerated) {
      desktop::base::logInfo("%s offers Venus capset %u and %llu MB of host-visible blob memory.",
                             name.c_str(), running.capsetVersion,
                             static_cast<unsigned long long>(running.apertureSize / (1024 * 1024)));
      context.results().initPresents(1).set(0, "gpu");
    }

    context.handles.provider = std::move(pair.second);
    // configure() began with a reset, so nothing a driver before this one left the device doing
    // still runs.
    context.results().setReset(true);
    context.reply();
    co_return;
  }

private:
  // Everything between reset and ready: feature negotiation, the control queue in device-reachable
  // memory, and the two command buffers.
  bool start(BoundDevice &device, ::Device::Reader description) {
    auto extent = static_cast<size_t>(description.getDmaSize());
    if (extent < kSmallSlotOffset + kPageSize) {
      desktop::base::logError("%s was given too little memory for its command buffers.",
                              device.name.c_str());
      return false;
    }

    device.dmaMapping = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, extent);
    auto base = reinterpret_cast<uint8_t *>(
        device.dmaMapping.map(device.dma, extent, desktop::MemoryPermissions::kReadWrite,
                              desktop::MemoryCache::kWriteBack, 0, device.dmaMapping.start()));
    device.pool = base;
    device.poolAddress = description.getDmaAddress();

    if (!configure(device)) {
      return false;
    }
    auto required = acceleratedFeatures(device);
    device.accelerated = required && ((device.negotiatedFeatures & required) == required);
    auto size = device.queueSize;

    // Every slot's command is two descriptors, so there are never more outstanding than the queue
    // holds. The small slots fill what the pool has after the large one.
    auto physical = description.getDmaAddress();
    device.slots.push_back({base + kRequestOffset, physical + kRequestOffset, kRequestExtent,
                            base + kResponseOffset, physical + kResponseOffset, kResponseExtent});
    auto small = std::min((extent - kSmallSlotOffset) / kPageSize,
                          std::min(kMaximumSmallSlots, static_cast<size_t>(size / 2 - 1)));
    for (size_t index = 0; index < small; ++index) {
      auto offset = kSmallSlotOffset + index * kPageSize;
      device.slots.push_back({base + offset, physical + offset, kSmallRequestExtent,
                              base + offset + kSmallRequestExtent,
                              physical + offset + kSmallRequestExtent, kSmallResponseExtent});
    }

    if (small == 0) {
      desktop::base::logError("%s's queue is too short for command slots.", device.name.c_str());
      return false;
    }
    return true;
  }

  // The display: a scanout for each the device has, and the first lit, with its resource, its
  // backing memory, and the scanout showing it. The first is lit even if the host does not show it,
  // at a size of the driver's own, since everything above lays out against the first output's mode.
  desktop::base::Async<bool> present(BoundDevice &device) {
    Commands commands(device, kRequestExtent);

    auto count = device.transport->readConfiguration(
        offsetof(desktop::virtiogpu::Configuration, scanoutCount));
    if (!count) {
      desktop::base::logError("%s has no scanout.", device.name.c_str());
      co_return false;
    }
    count = std::min(count, desktop::virtiogpu::kMaxScanouts);
    for (uint32_t index = 0; index < count; ++index) {
      device.scanouts.push_back(std::make_unique<Scanout>());
      device.scanouts.back()->index = index;
    }

    if (!co_await readDisplays(commands, device)) {
      co_return false;
    }

    auto &first = *device.scanouts.front();
    if (!first.connected) {
      desktop::base::logWarning("%s reports no enabled scanout; using %ux%u.", device.name.c_str(),
                                kFallbackWidth, kFallbackHeight);
      first.connected = true;
      first.reportedWidth = kFallbackWidth;
      first.reportedHeight = kFallbackHeight;
    }

    co_return co_await light(commands, device, first);
  }

  desktop::base::Executor &executor_;
  std::vector<std::unique_ptr<BoundDevice>> devices_;
  std::vector<std::unique_ptr<DeviceServer>> servers_;
};

// Called by the Loader when the Device Manager opens the name this process declares.
class ProviderImplementation : public desktop::rpc::Provider::Service {
public:
  ProviderImplementation(desktop::base::Executor &executor, VirtioGpu &driver)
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
  VirtioGpu &driver_;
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

  VirtioGpu driver(executor);
  ProviderImplementation answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
  server.start();

  executor.run();

  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}

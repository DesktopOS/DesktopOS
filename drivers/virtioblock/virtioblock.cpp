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
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/vmar.h>
#include <block.capnp.h>
#include <block.rpc.h>
#include <coroutine>
#include <deque>
#include <device.capnp.h>
#include <device.rpc.h>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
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
constexpr uint32_t kRequestFlush = 4;
constexpr uint8_t kStatusOk = 0;

// The read-only feature. A device offering it will refuse writes, and a driver that did not notice
// would discover that one failed request at a time.
constexpr uint64_t kFeatureReadOnly = uint64_t{1} << 5;

// The cache-flush feature. A device that does not offer it either has no write-back cache to empty
// or will not say when it has, and the difference does not matter to a caller: neither one can be
// asked to make an ordering promise, so flush() refuses rather than returning as though it had.
constexpr uint64_t kFeatureFlush = uint64_t{1} << 9;

// Where the capacity is in the device's configuration space, in 512-byte sectors.
constexpr size_t kConfigurationCapacity = 0;

// How many transfers this driver has outstanding at once, and how much each of them moves.
//
// One at a time was enough while every caller was a program asking for a sector. It is not enough
// for a file system whose reads are page faults: a faulting thread cannot usefully be told to ask
// again, so a request that finds every slot taken waits for one rather than being refused, and
// there are several so that waiting is rare.
constexpr size_t kMaxSlots = 8;
constexpr size_t kSlotSize = 8 * kPageSize;

// Three descriptors to a request, so the slots are what bound how many transfers are in flight and
// this is only what keeps offer() from ever failing for want of a descriptor. The rings still have
// to fit in the first kRequestOffset bytes, which at this size they do twice over.
constexpr uint16_t kQueueSize = 32;
static_assert(kMaxSlots * 3 <= kQueueSize);

// How the pool the Device Manager minted is divided: the rings, the request headers and the status
// bytes in the first page, and one payload slot per outstanding transfer after it. As many whole
// slots as the rest of the pool holds, so the driver follows the size it was given rather than
// restating it.
//
// Nothing here may share a descriptor with anything else: the device is given three addresses and
// writes to two of them, so a status byte cannot sit inside the request it reports on -- and two
// transfers in flight cannot share either of them.
constexpr size_t kRequestOffset = 0x800;
constexpr size_t kStatusOffset = 0xa00;
constexpr size_t kPayloadOffset = kPageSize;

static_assert(kRequestOffset + kMaxSlots * sizeof(Request) <= kStatusOffset);
static_assert(kStatusOffset + kMaxSlots <= kPayloadOffset);

// No slot, which is what asking for one answers with once the device has stopped.
constexpr size_t kNoSlot = ~size_t{0};

class SlotAwaiter;

// One transfer's share of the pool: the header the device reads, the byte it writes afterwards,
// and the memory the data moves through. A transfer holds one for as long as it is outstanding.
struct Slot {
  Request *request = nullptr;
  uint64_t requestAddress = 0;
  volatile uint8_t *status = nullptr;
  uint64_t statusAddress = 0;
  uint8_t *payload = nullptr;
  uint64_t payloadAddress = 0;

  bool busy = false;

  // Whether the chain below is one the device has been given. A slot is taken before its request is
  // built, so `head` means nothing until this says it does -- and a completion is matched by it.
  bool offered = false;
  bool completed = false;
  uint16_t head = 0;

  // The transfer waiting for that completion, resumed through the executor rather than inline: the
  // pump must not run an arbitrary amount of somebody else's work on its own stack.
  std::coroutine_handle<> waiter;
};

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

  // Where transfers run, sized once at bind and never resized: a transfer holds a reference to its
  // own across a suspension, and a vector that grew would move it out from under one.
  std::vector<Slot> slots;

  // Transfers with nowhere to run yet, in arrival order. A slot is handed straight to the front of
  // this rather than being marked free, so that a transfer arriving in between cannot take the one
  // somebody was woken for.
  std::deque<SlotAwaiter *> waiting;

  // Where a completion is delivered from and what runs a woken transfer. A pointer because a bound
  // device is built before it is attached to anything.
  desktop::base::Executor *executor = nullptr;

  // Set when the interrupt stopped answering. Every transfer then fails rather than waiting for a
  // completion that is not coming.
  bool stopped = false;

  uint64_t capacity = 0;
  bool readOnly = false;
  bool flushes = false;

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

// Takes a slot if one is free, or kNoSlot. Marking it taken here rather than where the request is
// built is what makes the answer a claim rather than an observation.
size_t takeSlot(BoundDevice &device) {
  for (size_t index = 0; index < device.slots.size(); ++index) {
    auto &slot = device.slots[index];
    if (slot.busy) {
      continue;
    }

    slot.busy = true;
    slot.offered = false;
    slot.completed = false;
    slot.waiter = {};
    return index;
  }

  return kNoSlot;
}

// Waits for a free slot and answers with the one it was given.
//
// The slot is handed over by whoever released it rather than looked for again on the way out. A
// transfer arriving between the wake and the resumption would otherwise take the slot this was
// woken for, and this would find none -- which is a race one thread is entirely capable of,
// because the wake is a queued continuation and not a resumption.
class SlotAwaiter {
public:
  explicit SlotAwaiter(BoundDevice &device) : device_(device) {}

  bool await_ready() {
    if (device_.stopped) {
      return true;
    }

    index_ = takeSlot(device_);
    return index_ != kNoSlot;
  }

  void await_suspend(std::coroutine_handle<> handle) {
    handle_ = handle;
    device_.waiting.push_back(this);
  }

  size_t await_resume() const { return index_; }

  void grant(size_t index) {
    index_ = index;
    device_.executor->ready(handle_);
  }

  // Woken with nothing, which is what a device that stopped answers every waiter with.
  void cancel() { device_.executor->ready(handle_); }

private:
  BoundDevice &device_;
  std::coroutine_handle<> handle_;
  size_t index_ = kNoSlot;
};

// Gives a slot back, handing it straight to the longest-waiting transfer if there is one. It stays
// marked taken across that handover, for the reason SlotAwaiter gives.
void releaseSlot(BoundDevice &device, size_t index) {
  auto &slot = device.slots[index];
  slot.offered = false;
  slot.completed = false;
  slot.waiter = {};

  if (device.waiting.empty()) {
    slot.busy = false;
    return;
  }

  auto *next = device.waiting.front();
  device.waiting.pop_front();
  next->grant(index);
}

// Waits for this slot's transfer to finish, or for the device to stop.
class CompletionAwaiter {
public:
  CompletionAwaiter(BoundDevice &device, size_t index) : device_(device), index_(index) {}

  bool await_ready() const { return device_.slots[index_].completed || device_.stopped; }
  void await_suspend(std::coroutine_handle<> handle) { device_.slots[index_].waiter = handle; }
  void await_resume() const {}

private:
  BoundDevice &device_;
  size_t index_;
};

// Queues whoever is waiting on a slot, if anyone is.
void wake(BoundDevice &device, Slot &slot) {
  if (!slot.waiter) {
    return;
  }

  auto waiter = slot.waiter;
  slot.waiter = {};
  device.executor->ready(waiter);
}

// Marks the slot whose chain this was as finished and queues its transfer.
void finishSlot(BoundDevice &device, uint16_t head) {
  for (auto &slot : device.slots) {
    if (!slot.offered || slot.completed || (slot.head != head)) {
      continue;
    }

    slot.completed = true;
    wake(device, slot);
    return;
  }

  desktop::base::logWarning("%s completed a chain at %u that nothing was waiting for.",
                            device.name.c_str(), head);
}

// Takes every completion the device reports and hands each one back to the transfer waiting for it.
//
// One of these per device rather than each transfer awaiting the interrupt itself. The line says
// only that something finished, so a transfer that waited on it directly would wake for every other
// transfer's completion too and would have to work out whether its own was among them -- which is
// this loop, written once per waiter instead of once.
desktop::base::Task pump(desktop::base::Executor &executor, BoundDevice &device) {
  for (;;) {
    auto status = co_await desktop::base::Awaitable(executor, device.interrupt.handle());
    if (status != desktop::SystemCallError::kSuccess) {
      desktop::base::logWarning("%s's interrupt stopped answering with %ld.", device.name.c_str(),
                                static_cast<long>(status));

      // Nothing else will ever wake these, so every transfer is told now rather than left holding a
      // slot for a completion that is not coming.
      device.stopped = true;
      for (auto &slot : device.slots) {
        wake(device, slot);
      }

      while (!device.waiting.empty()) {
        auto *waiting = device.waiting.front();
        device.waiting.pop_front();
        waiting->cancel();
      }

      co_return;
    }

    // The device first and the kernel second. The device goes on asserting the line until its
    // interrupt status is acknowledged, so acknowledging the object first would unmask a line that
    // is still raised and arrive straight back here.
    auto raised = device.transport->interruptStatus();
    if (raised) {
      device.transport->acknowledgeInterrupt(raised);
    }

    device.interrupt.acknowledge();

    // Every completion the ring holds, not one: an interrupt says that the used ring moved and not
    // by how much, and several transfers can finish behind one line.
    uint16_t head = 0;
    uint32_t written = 0;
    while (device.queue.take(head, written)) {
      finishSlot(device, head);
    }
  }
}
} // namespace

// What a caller gets when it opens a block device.
class BlockService : public desktop::rpc::Block::Service {
public:
  // No executor of its own. A transfer waits for a slot and then for its completion, and both of
  // those are handed back to it by the device's pump through the executor the device holds.
  explicit BlockService(BoundDevice &device) : device_(device) {}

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

  // Empties the device's write-back cache, and does not answer until it has.
  //
  // Two descriptors rather than three, which is the whole difference from a transfer: the
  // specification gives a flush no data, so the chain is the header the device reads and the status
  // byte it writes. It takes a slot anyway -- for the header and the status byte it needs somewhere
  // to put, and because a flush that could not be counted among the outstanding transfers would be
  // a completion the pump had no slot to deliver to.
  desktop::base::rpc::Handled flush(FlushContext context) override {
    if (!device_.flushes) {
      context.fail(desktop::SystemCallError::kNoCall);
      co_return;
    }

    auto index = co_await SlotAwaiter(device_);
    if (index == kNoSlot) {
      context.fail(desktop::SystemCallError::kNotReady);
      co_return;
    }

    auto &slot = device_.slots[index];

    slot.request->type = kRequestFlush;
    slot.request->reserved = 0;
    slot.request->sector = 0;
    *slot.status = 0xff;

    desktop::virtio::Queue::Buffer buffers[] = {
        {slot.requestAddress, sizeof(Request), false},
        {slot.statusAddress, 1, true},
    };

    if (!device_.queue.offer(buffers, 2, slot.head)) {
      releaseSlot(device_, index);
      context.fail(desktop::SystemCallError::kNotReady);
      co_return;
    }

    slot.offered = true;
    device_.transport->notify(0);

    co_await CompletionAwaiter(device_, index);

    if (device_.stopped) {
      releaseSlot(device_, index);
      context.fail(desktop::SystemCallError::kCanceled);
      co_return;
    }

    auto status = *slot.status;
    releaseSlot(device_, index);

    if (status != kStatusOk) {
      desktop::base::logError("%s failed a flush with status %u.", device_.name.c_str(), status);
      context.fail(desktop::SystemCallError::kUnexpected);
      co_return;
    }

    context.reply();
    co_return;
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

    // As much as fits in one slot, which is what bounds one request. A caller that wants more asks
    // again and is told how much moved, so it knows where to ask from.
    auto most = static_cast<uint32_t>(kSlotSize / kBlockSize);
    if (count > most) {
      count = most;
    }

    // Waits rather than refusing. Being told kNotReady is only useful to a caller that can choose
    // when to come back, and the callers this has now are page faults.
    auto index = co_await SlotAwaiter(device_);
    if (index == kNoSlot) {
      context.fail(desktop::SystemCallError::kNotReady);
      co_return;
    }

    auto &slot = device_.slots[index];
    auto length = static_cast<size_t>(count) * kBlockSize;

    try {
      Window window(buffer, static_cast<size_t>(offset) + length, !writing);

      if (writing) {
        memcpy(slot.payload, window.base() + offset, length);
      }

      slot.request->type = writing ? kRequestWrite : kRequestRead;
      slot.request->reserved = 0;
      slot.request->sector = block;

      // Something the device would never write, so that a status the device did not touch does not
      // read as success.
      *slot.status = 0xff;

      // Three descriptors, which is what makes a block request a chain: the device reads the
      // header, reads or writes the payload, and writes the status byte.
      desktop::virtio::Queue::Buffer buffers[] = {
          {slot.requestAddress, sizeof(Request), false},
          {slot.payloadAddress, static_cast<uint32_t>(length), !writing},
          {slot.statusAddress, 1, true},
      };

      if (!device_.queue.offer(buffers, 3, slot.head)) {
        releaseSlot(device_, index);
        context.fail(desktop::SystemCallError::kNotReady);
        co_return;
      }

      slot.offered = true;
      device_.transport->notify(0);

      // The pump takes the completion off the ring and wakes this. Which is the whole reason for
      // it: the interrupt says that something finished, and with several transfers outstanding the
      // one that finished is usually not this one.
      co_await CompletionAwaiter(device_, index);

      if (device_.stopped) {
        releaseSlot(device_, index);
        context.fail(desktop::SystemCallError::kCanceled);
        co_return;
      }

      auto status = *slot.status;
      if (status != kStatusOk) {
        desktop::base::logError("%s failed a transfer at block %llu with status %u.",
                                device_.name.c_str(), static_cast<unsigned long long>(block),
                                status);
        releaseSlot(device_, index);
        context.fail(desktop::SystemCallError::kUnexpected);
        co_return;
      }

      if (!writing) {
        memcpy(window.base() + offset, slot.payload, length);
      }
    } catch (const std::exception &thrown) {
      desktop::base::logError("%s could not reach the caller's buffer: %s.", device_.name.c_str(),
                              thrown.what());
      releaseSlot(device_, index);
      context.fail(desktop::SystemCallError::kAccess);
      co_return;
    }

    releaseSlot(device_, index);
    context.results().setTransferred(count);
    context.reply();
    co_return;
  }

  BoundDevice &device_;
};

// The manager's end: one connect per caller, each getting a server of its own.
class DeviceServer : public desktop::rpc::DeviceProvider::Service {
public:
  DeviceServer(desktop::base::Executor &executor, BoundDevice &device)
      : executor_(executor), device_(device), service_(device) {}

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
    desktop::base::Channel transport{desktop::base::ChannelRef(context.paramHandles.transport)};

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
      desktop::base::logError("Could not start %s: %s.", name.c_str(), thrown.what());
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }

    // Only now, because a pump that ran before the queue existed would be waiting on a line no
    // device is programmed to raise -- and because it is the completions of transfers, and there
    // are no callers to make one until the provider below is answered.
    executor_.spawn(pump(executor_, *device));

    auto pair = desktop::base::Channel::create();
    device->provider = std::move(pair.first);

    servers_.push_back(std::make_unique<DeviceServer>(executor_, *device));
    device->providerServer = std::make_unique<desktop::rpc::DeviceProvider::Server>(
        executor_, device->provider.handle(), *servers_.back());
    device->providerServer->start();

    desktop::base::logInfo("Took %s: %llu blocks of %u bytes%s%s, interrupt %u.", name.c_str(),
                           static_cast<unsigned long long>(device->capacity), kBlockSize,
                           device->readOnly ? ", read only" : "",
                           device->flushes ? "" : ", no cache flush",
                           description.getInterruptNumber());

    context.handles.provider = pair.second.release();
    devices_.push_back(std::move(device));
    context.reply();
    co_return;
  }

private:
  bool start(BoundDevice &device, ::Device::Reader description) {
    auto extent = static_cast<size_t>(description.getDmaSize());
    if (extent <= kPayloadOffset) {
      desktop::base::logError("%s was given too little memory to transfer through.",
                              device.name.c_str());
      return false;
    }

    device.executor = &executor_;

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
        desktop::base::logError("%s could not be given an interrupt: %s.", device.name.c_str(),
                                reason);
        return false;
      }
    }

    uint64_t settled = 0;
    if (!device.transport->negotiate(kFeatureReadOnly | kFeatureFlush, settled)) {
      desktop::base::logError("Could not agree on features with %s.", device.name.c_str());
      return false;
    }

    device.readOnly = (settled & kFeatureReadOnly) != 0;
    device.flushes = (settled & kFeatureFlush) != 0;

    // The capacity is in the device's own configuration space rather than in any register the
    // transport defines, and it is in 512-byte sectors whatever the device calls a block.
    uint64_t capacity = device.transport->readConfiguration(kConfigurationCapacity);
    capacity |= uint64_t{device.transport->readConfiguration(kConfigurationCapacity + 4)} << 32;
    device.capacity = capacity;

    if (!capacity) {
      desktop::base::logError("%s has no capacity.", device.name.c_str());
      return false;
    }

    auto maximum = device.transport->queueSizeMax(0);
    if (!maximum) {
      desktop::base::logError("%s has no request queue.", device.name.c_str());
      return false;
    }

    auto size = maximum < kQueueSize ? maximum : kQueueSize;
    if (!device.queue.create(size, device.pool, device.poolAddress, kRequestOffset)) {
      desktop::base::logError("%s's queue does not fit in the memory it was given.",
                              device.name.c_str());
      return false;
    }

    // One slot per transfer this will have outstanding, as many as the pool holds whole. The first
    // page is the rings and the per-slot headers and status bytes; everything after it is payload.
    auto slots = (extent - kPayloadOffset) / kSlotSize;
    if (slots > kMaxSlots) {
      slots = kMaxSlots;
    }

    if (!slots) {
      desktop::base::logError("%s was given too little memory to transfer through.",
                              device.name.c_str());
      return false;
    }

    device.slots.resize(slots);
    for (size_t index = 0; index < slots; ++index) {
      auto &slot = device.slots[index];
      auto request = kRequestOffset + index * sizeof(Request);
      auto status = kStatusOffset + index;
      auto payload = kPayloadOffset + index * kSlotSize;

      slot.request = reinterpret_cast<Request *>(device.pool + request);
      slot.requestAddress = device.poolAddress + request;
      slot.status = device.pool + status;
      slot.statusAddress = device.poolAddress + status;
      slot.payload = device.pool + payload;
      slot.payloadAddress = device.poolAddress + payload;
    }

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

  VirtioBlock driver(executor);
  ProviderImplementation answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, provider, answering);
  server.start();

  executor.run();

  desktop::base::logError("The loop ended, which it should not have.");
  return 1;
}

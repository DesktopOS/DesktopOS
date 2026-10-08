/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Virtio block driver
 *   Desktop Drivers
 **********************************************************/
#include <virtio/pci.h>
#include <virtio/queue.h>
#include <virtio/transport.h>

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
#include <base/waiters.h>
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

// Fixed by virtio for block devices regardless of the medium. A device with a different physical
// block size reports it through a feature this driver does not negotiate.
constexpr uint32_t kBlockSize = 512;

// The request header the device reads before each transfer, and the status byte it writes after.
// Both layouts are fixed by the specification.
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

// The read-only feature. A device offering it refuses writes, which a driver ignoring it would
// discover one failed request at a time.
constexpr uint64_t kFeatureReadOnly = uint64_t{1} << 5;

// The cache-flush feature. A device without it either has no write-back cache or will not report
// flushing it; either way it cannot promise ordering, so flush() refuses rather than pretending to
// succeed.
constexpr uint64_t kFeatureFlush = uint64_t{1} << 9;

// The capacity's position in configuration space, in 512-byte sectors.
constexpr size_t kConfigurationCapacity = 0;

// How many transfers may be outstanding at once, and how much each moves.
//
// File system reads are page faults, and a faulting thread cannot be told to retry, so a request
// that finds every slot taken waits for one rather than being refused, and there are several slots
// so waiting is rare.
//
// A slot holds as much as the file system asks for in one request (kPieceSize in
// library/filesystem/reader.cpp): a request costs about the same however much it moves, so a
// smaller slot would split each one in two. virtioblock.json's 512 KB pool holds seven.
constexpr size_t kMaxSlots = 8;
constexpr size_t kSlotSize = 16 * kPageSize;

// Three descriptors per request, so slots bound the number of transfers in flight and this only
// ensures offer() never runs out of descriptors. The rings must fit in the first kRequestOffset
// bytes, which they do with room to spare.
constexpr uint16_t kQueueSize = 32;
static_assert(kMaxSlots * 3 <= kQueueSize);

// Division of the Device Manager's pool: the rings, request headers and status bytes in the first
// page, then one payload slot per outstanding transfer, as many as the rest of the pool holds, so
// the driver adapts to the size it was given.
//
// No two parts may share a descriptor: the device receives three addresses and writes to two, so a
// status byte cannot sit inside the request it reports on, and concurrent transfers cannot share
// either.
constexpr size_t kRequestOffset = 0x800;
constexpr size_t kStatusOffset = 0xa00;
constexpr size_t kPayloadOffset = kPageSize;

static_assert(kRequestOffset + kMaxSlots * sizeof(Request) <= kStatusOffset);
static_assert(kStatusOffset + kMaxSlots <= kPayloadOffset);

// No slot: the answer once the device has stopped.
constexpr size_t kNoSlot = ~size_t{0};

class SlotAwaiter;

// One transfer's share of the pool: the header the device reads, the status byte it writes, and the
// data buffer. A transfer holds one while outstanding.
struct Slot {
  Request *request = nullptr;
  uint64_t requestAddress = 0;
  volatile uint8_t *status = nullptr;
  uint64_t statusAddress = 0;
  uint8_t *payload = nullptr;
  uint64_t payloadAddress = 0;

  bool busy = false;

  // Whether the chain below has been given to the device. A slot is taken before its request is
  // built, so `head` is valid only once this is set; completions are matched by it.
  bool offered = false;
  bool completed = false;
  uint16_t head = 0;

  // The transfer waiting for this completion, resumed through the executor rather than inline, so
  // the pump does not run arbitrary work on its own stack.
  std::coroutine_handle<> waiter;
};

struct BoundDevice {
  std::string name;

  // One of the two transports, used through the common interface. The bus is decided at bind and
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

  // The interrupt programming the device needs. Stored rather than applied on arrival, since a
  // device reset clears the MSI-X capability, so programming must follow the reset.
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

  // Transfer slots, sized once at bind and never resized, since a transfer holds a reference to its
  // own across suspensions and a growing vector would move it.
  std::vector<Slot> slots;

  // Transfers waiting for a slot, in arrival order. A freed slot goes directly to the front of this
  // queue rather than being marked free, so a transfer arriving in between cannot take the slot
  // someone was woken for.
  std::deque<SlotAwaiter *> waiting;

  // Delivers completions and runs woken transfers. A pointer because a bound device is constructed
  // before it is attached.
  desktop::base::Executor *executor = nullptr;

  // Set when the interrupt stops working. Every transfer then fails rather than waiting for a
  // completion that will not come.
  bool stopped = false;

  // Set between suspend and resume. A transfer arriving meanwhile waits in `resumed` before taking
  // a slot, and suspend waits in `released` for the ones already holding a slot to finish. Created
  // with the executor, at start.
  bool suspended = false;
  std::unique_ptr<desktop::base::Waiters> resumed;
  std::unique_ptr<desktop::base::Waiters> released;

  uint64_t capacity = 0;
  bool readOnly = false;
  bool flushes = false;

  std::unique_ptr<desktop::rpc::DeviceProvider::Server> providerServer;
};

// A register window, mapped uncached so accesses reach the device.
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

// The caller's buffer, mapped for the duration of one transfer.
//
// The device cannot use it directly: devices address memory physically, neither architecture has an
// IOMMU, and an ordinary pageset is scattered pages whose addresses are unknown here. So transfers
// go through the Device Manager's pool, and this is the other end of that copy.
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

// Takes a free slot, or returns kNoSlot. Marking it taken here, not when the request is built,
// makes this a claim rather than an observation.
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

// Waits for a free slot and returns the one it was given.
//
// The releaser hands the slot over directly rather than this searching again on resumption.
// Otherwise a transfer arriving between the wake and the resumption could take the slot, a race
// possible even on one thread, since waking queues a continuation rather than resuming immediately.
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

  // Woken with no slot, which is how a stopped device answers every waiter.
  void cancel() { device_.executor->ready(handle_); }

private:
  BoundDevice &device_;
  std::coroutine_handle<> handle_;
  size_t index_ = kNoSlot;
};

// Releases a slot, handing it directly to the longest-waiting transfer if there is one. It stays
// marked taken across the handover, for the reason SlotAwaiter gives.
void releaseSlot(BoundDevice &device, size_t index) {
  auto &slot = device.slots[index];
  slot.offered = false;
  slot.completed = false;
  slot.waiter = {};

  if (device.waiting.empty()) {
    slot.busy = false;
    device.released->notify();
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

// Wakes the transfer waiting on a slot, if any.
void wake(BoundDevice &device, Slot &slot) {
  if (!slot.waiter) {
    return;
  }

  auto waiter = slot.waiter;
  slot.waiter = {};
  device.executor->ready(waiter);
}

// Marks the slot owning this chain as finished and wakes its transfer.
void finishSlot(BoundDevice &device, uint16_t head) {
  for (auto &slot : device.slots) {
    if (!slot.offered || slot.completed || (slot.head != head)) {
      continue;
    }

    slot.completed = true;
    wake(device, slot);
    return;
  }

  desktop::base::logWarning("%s completed an unexpected chain at %u.", device.name.c_str(), head);
}

// Takes every completion the device reports and hands each to its waiting transfer.
//
// One per device rather than each transfer waiting on the interrupt: the line only says something
// finished, so a transfer waiting directly would wake for every other completion too and have to
// check whether its own was among them, duplicating this loop in every waiter.
desktop::base::Task pump(desktop::base::Executor &executor, BoundDevice &device) {
  for (;;) {
    auto status = co_await desktop::base::Awaitable(executor, device.interrupt.handle());
    if (status != desktop::SystemCallError::kSuccess) {
      desktop::base::logWarning("Waiting for %s's interrupt failed with %ld.", device.name.c_str(),
                                static_cast<long>(status));

      // Nothing else will wake these, so every transfer is failed now rather than left holding a
      // slot.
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

    // The device first, then the kernel. The device keeps asserting the line until its interrupt
    // status is acknowledged, so acknowledging the kernel object first would unmask a
    // still-asserted line and immediately re-enter here.
    auto raised = device.transport->interruptStatus();
    if (raised) {
      device.transport->acknowledgeInterrupt(raised);
    }

    device.interrupt.acknowledge();

    // Every completion in the ring, not just one: an interrupt only says the used ring advanced,
    // and several transfers can complete per interrupt.
    uint16_t head = 0;
    uint32_t written = 0;
    while (device.queue.take(head, written)) {
      finishSlot(device, head);
    }
  }
}
// Takes the device from reset to running: at bind, and again on waking from suspend, which reset
// it. Everything it sets is the device's; the slots and the pool stay as start() laid them out.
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

  uint64_t settled = 0;
  if (!device.transport->negotiate(kFeatureReadOnly | kFeatureFlush, settled)) {
    desktop::base::logError("Feature negotiation with %s failed.", device.name.c_str());
    return false;
  }

  device.readOnly = (settled & kFeatureReadOnly) != 0;
  device.flushes = (settled & kFeatureFlush) != 0;

  // The capacity is in the device's configuration space rather than a transport register, in
  // 512-byte sectors regardless of the device's block size.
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

  // Laid out afresh each time, which also empties it: after a reset the device has forgotten
  // every chain, and nothing is outstanding when this runs.
  auto size = maximum < kQueueSize ? maximum : kQueueSize;
  if (!device.queue.create(size, device.pool, device.poolAddress, kRequestOffset)) {
    desktop::base::logError("%s's queue does not fit in its memory.", device.name.c_str());
    return false;
  }

  device.transport->startQueue(0, size, device.queue.layout().descriptors,
                               device.queue.layout().driverRing, device.queue.layout().deviceRing);
  device.transport->finish();
  return true;
}
} // namespace

// The service a caller gets when it opens a block device.
class BlockService : public desktop::rpc::Block::Service {
public:
  // No executor of its own. Slot handoffs and completions are delivered by the device's pump
  // through the device's executor.
  explicit BlockService(BoundDevice &device) : device_(device) {}

  desktop::base::rpc::Handled info(InfoContext context) override {
    context.results().setBlockSize(kBlockSize);
    context.results().setBlockCount(device_.capacity);
    context.results().setReadOnly(device_.readOnly);
    context.results().setMedium(::Medium::VIRTIO);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled read(ReadContext context) override {
    return transfer(std::move(context), false);
  }

  desktop::base::rpc::Handled write(WriteContext context) override {
    return transfer(std::move(context), true);
  }

  // Flushes the device's write-back cache, replying only once it is done.
  //
  // Two descriptors rather than three, the only difference from a transfer: a flush carries no
  // data, so the chain is the header the device reads and the status byte it writes. It still takes
  // a slot, for the header and status byte's memory, and so the pump has a slot to deliver its
  // completion to.
  desktop::base::rpc::Handled flush(FlushContext context) override {
    if (!device_.flushes) {
      context.fail(desktop::SystemCallError::kNoCall);
      co_return;
    }

    while (device_.suspended) {
      co_await *device_.resumed;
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
  // One transfer in either direction.
  //
  // Reads and writes differ in one request field and the copy direction, so they share one function
  // rather than two copies of the bounds arithmetic, only one of which a read test would exercise.
  template <typename Context> desktop::base::rpc::Handled transfer(Context context, bool writing) {
    auto block = context.params().getBlock();
    auto count = context.params().getCount();
    auto offset = context.params().getOffset();
    desktop::base::PagesetRef buffer(context.paramHandles.buffer.handle());

    if (!count || !buffer.valid()) {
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

    // At most one slot's worth, which bounds a single request. A caller wanting more asks again,
    // using the returned byte count to know where to continue.
    auto most = static_cast<uint32_t>(kSlotSize / kBlockSize);
    if (count > most) {
      count = most;
    }

    // Waits rather than refusing, through a suspend as for a slot. kNotReady only helps a caller
    // that can choose when to retry, and the callers here are page faults.
    while (device_.suspended) {
      co_await *device_.resumed;
    }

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

      // A value the device never writes, so an untouched status does not read as success.
      *slot.status = 0xff;

      // Three descriptors form a block request chain: the device reads the header, reads or writes
      // the payload, and writes the status byte.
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

      // The pump takes the completion from the ring and wakes this. That is why the pump exists:
      // the interrupt only says something finished, and with several transfers outstanding it is
      // usually another one.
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
      desktop::base::logError("%s could not map the caller's buffer: %s.", device_.name.c_str(),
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

// One caller's connection. The server is declared after the service it answers through, so it is
// destroyed first.
struct Caller {
  explicit Caller(BoundDevice &device) : service(device) {}

  BlockService service;
  std::unique_ptr<desktop::rpc::Block::Server> server;
};

// The manager's side: one service and server per connecting caller.
class DeviceServer : public desktop::rpc::DeviceProvider::Service {
public:
  DeviceServer(desktop::base::Executor &executor, BoundDevice &device)
      : executor_(executor), device_(device) {}

  desktop::base::rpc::Handled connect(ConnectContext context) override {
    // Callers that have gone, with no call still being answered.
    std::erase_if(callers_, [](const auto &caller) {
      return caller->server->finished() && caller->server->idle();
    });

    auto caller = std::make_unique<Caller>(device_);
    caller->server = std::make_unique<desktop::rpc::Block::Server>(
        executor_, context.paramHandles.client.take(), caller->service);
    caller->server->start();
    callers_.push_back(std::move(caller));

    context.reply();
    co_return;
  }

  // Holds new transfers, waits out the ones the device has, and resets it so it uses no memory
  // while the machine sleeps.
  desktop::base::rpc::Handled suspend(SuspendContext context) override {
    device_.suspended = true;
    auto busy = [this] {
      for (const auto &slot : device_.slots) {
        if (slot.busy) {
          return true;
        }
      }
      return false;
    };
    while (busy()) {
      co_await *device_.released;
    }

    device_.transport->reset();
    context.reply();
    co_return;
  }

  // Sets the device up again as bind did, and lets the held transfers through.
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
  std::vector<std::unique_ptr<Caller>> callers_;
};

class VirtioBlock : public desktop::rpc::DriverProvider::Service {
public:
  explicit VirtioBlock(desktop::base::Executor &executor) : executor_(executor) {}

  desktop::base::rpc::Handled bind(BindContext context) override {
    auto description = context.params().getDevice();
    std::string name = description.getName().cStr();
    desktop::base::Channel transport = context.paramHandles.transport.take();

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

    // Only now: a pump started before the queue existed would wait on a line no device is
    // programmed to raise, and completions need transfers, which need callers, which arrive only
    // after the provider below is answered.
    executor_.spawn(pump(executor_, *device));

    auto pair = desktop::base::Channel::create();

    servers_.push_back(std::make_unique<DeviceServer>(executor_, *device));
    device->providerServer = std::make_unique<desktop::rpc::DeviceProvider::Server>(
        executor_, std::move(pair.first), *servers_.back());
    device->providerServer->start();

    desktop::base::logInfo("Took %s: %llu blocks of %u bytes%s%s, interrupt %u.", name.c_str(),
                           static_cast<unsigned long long>(device->capacity), kBlockSize,
                           device->readOnly ? ", read only" : "",
                           device->flushes ? "" : ", no cache flush",
                           description.getInterruptNumber());

    context.handles.provider = std::move(pair.second);
    devices_.push_back(std::move(device));
    context.reply();
    co_return;
  }

private:
  bool start(BoundDevice &device, ::Device::Reader description) {
    auto extent = static_cast<size_t>(description.getDmaSize());
    if (extent <= kPayloadOffset) {
      desktop::base::logError("%s was given too little DMA memory.", device.name.c_str());
      return false;
    }

    device.executor = &executor_;
    device.resumed = std::make_unique<desktop::base::Waiters>(executor_);
    device.released = std::make_unique<desktop::base::Waiters>(executor_);

    device.dmaMapping = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, extent);
    device.pool = reinterpret_cast<uint8_t *>(
        device.dmaMapping.map(device.dma, extent, desktop::MemoryPermissions::kReadWrite,
                              desktop::MemoryCache::kWriteBack, 0, device.dmaMapping.start()));
    device.poolAddress = description.getDmaAddress();

    // One slot per outstanding transfer, as many as fit in the pool. The first page holds the rings
    // and the per-slot headers and status bytes; everything after is payload.
    auto slots = (extent - kPayloadOffset) / kSlotSize;
    if (slots > kMaxSlots) {
      slots = kMaxSlots;
    }

    if (!slots) {
      desktop::base::logError("%s was given too little DMA memory.", device.name.c_str());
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

    return configure(device);
  }

  desktop::base::Executor &executor_;
  std::vector<std::unique_ptr<BoundDevice>> devices_;
  std::vector<std::unique_ptr<DeviceServer>> servers_;
};

// Called by the Loader when the Device Manager opens the name this process declares.
class ProviderImplementation : public desktop::rpc::Provider::Service {
public:
  ProviderImplementation(desktop::base::Executor &executor, VirtioBlock &driver)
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
  VirtioBlock &driver_;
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

  VirtioBlock driver(executor);
  ProviderImplementation answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
  server.start();

  executor.run();

  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}

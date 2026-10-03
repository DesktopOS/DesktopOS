/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Virtio network driver
 *   Desktop Drivers
 **********************************************************/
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
#include <bitset>
#include <cstring>
#include <deque>
#include <device.capnp.h>
#include <device.rpc.h>
#include <ethernet.capnp.h>
#include <ethernet.rpc.h>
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
constexpr uint32_t kBuffers = kReceiveBuffers + kTransmitBuffers;

// Two buffers per page, so none crosses a page boundary and each is physically contiguous in a pool
// of scattered pages.
constexpr uint32_t kBufferSize = 2048;
constexpr size_t kPoolSize = size_t{kBuffers} * kBufferSize;
constexpr size_t kPoolPages = kPoolSize / kPageSize;
static_assert(kPageSize % kBufferSize == 0);

// The header the device reads before every transmitted frame and writes before every received one.
// With VERSION_1 it is always the 12-byte form that includes num_buffers. It shares the frame's
// buffer and descriptor, which is what `headroom` in Ethernet.info reports.
constexpr uint32_t kHeaderSize = 12;

// Where received frames start. The header occupies the 12 bytes before it, and the 14-byte Ethernet
// header that follows leaves the network header four-byte aligned.
constexpr uint32_t kReceiveOffset = 18;

// A frame's Ethernet header, the shortest frame worth delivering or sending.
constexpr uint32_t kEthernetHeader = 14;

// What one receive reply carries at most, so a reply stays small when frames have piled up.
constexpr uint32_t kMaxBatch = 32;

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

constexpr uint32_t kDefaultMtu = 1500;

// Who holds a buffer. Each buffer is in exactly one state, and every transition is checked, so a
// client returning a buffer twice or a device completing one it was never given is caught.
enum class Holder : uint8_t {
  kDriver,
  kDevice,
  // Received and waiting for a receive call.
  kReady,
  kClient,
};

// Coroutines waiting for one kind of change. Woken all at once; each rechecks its condition.
class Waiters {
public:
  explicit Waiters(base::Executor &executor) : executor_(executor) {}
  bool await_ready() const noexcept { return false; }
  void await_suspend(std::coroutine_handle<> waiter) { waiting_.push_back(waiter); }
  void await_resume() const noexcept {}
  void notify() {
    // Taken first: ready() may resume inline and register another wait.
    auto pending = std::exchange(waiting_, {});
    for (auto waiter : pending) {
      executor_.ready(waiter);
    }
  }

private:
  base::Executor &executor_;
  std::vector<std::coroutine_handle<>> waiting_;
};

class EthernetService;

struct BoundDevice {
  explicit BoundDevice(base::Executor &executor)
      : executor(executor), linkChanged(executor), received(executor), freed(executor) {}

  base::Executor &executor;
  std::string name;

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

  // The Device Manager's pool, holding only the two queues' rings, a page each. Frames are in
  // `pool`, which is shared with the client.
  base::Pageset dma;
  base::Vmar dmaMapping;
  uint8_t *rings = nullptr;
  uint64_t ringsAddress = 0;

  uint64_t features = 0;
  uint8_t address[6] = {};
  uint32_t mtu = kDefaultMtu;

  // Link state and the Ethernet.linkState generation. Zero is reserved for an immediate read.
  ::Ethernet::Link link = ::Ethernet::Link::DOWN;
  uint64_t linkGeneration = 1;
  uint64_t linkIdentity = 0;
  Waiters linkChanged;

  // The frame path, present while a connection has it open. The pool is created per opening and
  // revoked at close, after a reset has stopped the device using it, so a later client never sees
  // an earlier one's frames.
  EthernetService *owner = nullptr;
  base::Pageset pool;
  base::Vmar poolMapping;
  uint8_t *frames = nullptr;
  std::array<uint64_t, kBuffers> physical{};
  std::array<Holder, kBuffers> holders{};
  std::deque<std::pair<uint32_t, uint32_t>> ready;
  std::vector<uint32_t> free;
  std::array<uint32_t, kQueueSize> receiveHeads{};
  std::array<uint32_t, kQueueSize> transmitHeads{};
  Waiters received;
  Waiters freed;

  // Set once the device is gone or failed; everything after fails with kCanceled.
  bool dead = false;

  base::Channel provider;
  std::unique_ptr<rpc::DeviceProvider::Server> providerServer;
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
::Ethernet::Link readLink(BoundDevice &device) {
  if (!(device.features & (uint64_t{1} << kFeatureStatus))) {
    return ::Ethernet::Link::UP;
  }

  return (readConfiguration16(device, kConfigurationStatus) & kStatusLinkUp)
             ? ::Ethernet::Link::UP
             : ::Ethernet::Link::DOWN;
}

void setLink(BoundDevice &device, ::Ethernet::Link link) {
  if (device.link == link) {
    return;
  }

  device.link = link;
  if (link == ::Ethernet::Link::UP) {
    ++device.linkIdentity;
  }

  if (!++device.linkGeneration) {
    ++device.linkGeneration;
  }

  device.linkChanged.notify();
}

// Everything between reset and ready: features, message interrupt programming and both queues,
// empty. Called at bind and again to stop the device using a pool that is about to be revoked,
// since a reset is the only way to take back buffers a virtio network device holds.
bool configure(BoundDevice &device) {
  device.transport->begin();

  // After the reset, not before: a device reset clears the MSI-X capability.
  if (device.onPci) {
    const char *reason = nullptr;
    if (!device.pci.useMessageInterrupt(device.bars, device.messageAddress, device.messageData,
                                        reason)) {
      base::logError("Could not program %s's interrupt: %s.", device.name.c_str(), reason);
      return false;
    }
  }

  auto wanted =
      (uint64_t{1} << kFeatureMtu) | (uint64_t{1} << kFeatureMac) | (uint64_t{1} << kFeatureStatus);
  if (!device.transport->negotiate(wanted, device.features)) {
    base::logError("Feature negotiation with %s failed.", device.name.c_str());
    return false;
  }

  for (auto queue : {kReceiveQueue, kTransmitQueue}) {
    if (device.transport->queueSizeMax(queue) < kQueueSize) {
      base::logError("%s's queue %u is smaller than %u entries.", device.name.c_str(), queue,
                     kQueueSize);
      return false;
    }
  }

  if (!device.receiveQueue.create(kQueueSize, device.rings, device.ringsAddress, kPageSize) ||
      !device.transmitQueue.create(kQueueSize, device.rings + kPageSize,
                                   device.ringsAddress + kPageSize, kPageSize)) {
    base::logError("%s's queues do not fit in a page each.", device.name.c_str());
    return false;
  }

  for (auto [queue, ring] :
       {std::pair{kReceiveQueue, &device.receiveQueue}, {kTransmitQueue, &device.transmitQueue}}) {
    device.transport->startQueue(queue, kQueueSize, ring->layout().descriptors,
                                 ring->layout().driverRing, ring->layout().deviceRing);
  }

  device.transport->finish();
  return true;
}

// Offers a receive buffer to the device. Cannot fail while the queue holds every receive buffer.
void post(BoundDevice &device, uint32_t buffer) {
  uint16_t head = 0;
  auto start = kReceiveOffset - kHeaderSize;
  device.receiveQueue.offer(device.physical[buffer] + start, kBufferSize - start, true, head);
  device.receiveHeads[head] = buffer;
  device.holders[buffer] = Holder::kDevice;
}

// Takes the frame path back from its owner: resets the device so it holds no buffer, then revokes
// the pool. Waiting calls wake and find they no longer own it.
void closeFramePath(BoundDevice &device) {
  if (!device.owner) {
    return;
  }

  device.owner = nullptr;
  device.ready.clear();
  device.free.clear();

  if (!device.dead && !configure(device)) {
    device.transport->fail();
    device.dead = true;
  }

  device.poolMapping = {};
  device.frames = nullptr;
  if (device.pool.valid()) {
    device.pool.revoke();
    device.pool = {};
  }

  device.received.notify();
  device.freed.notify();
}

// Stops the device for good: it was detached or misbehaved.
void shutdown(BoundDevice &device) {
  if (device.dead) {
    return;
  }

  device.dead = true;
  device.transport->begin();
  device.transport->fail();
  closeFramePath(device);
  device.linkChanged.notify();
}

// Moves completions to where they belong: received frames to the ready list, sent buffers back to
// the free set. A completion naming a buffer the device was not given means the device or the
// driver lost track, and nothing after it can be trusted.
bool collect(BoundDevice &device) {
  uint16_t head = 0;
  uint32_t length = 0;
  auto reposted = false;
  auto arrived = false;

  while (device.receiveQueue.take(head, length)) {
    auto buffer = device.receiveHeads[head % kQueueSize];
    if (!device.owner || device.holders[buffer] != Holder::kDevice) {
      return false;
    }

    // A frame too short to have an Ethernet header, or longer than the buffer, is dropped by
    // offering the buffer again.
    if (length < kHeaderSize + kEthernetHeader ||
        length > kBufferSize - (kReceiveOffset - kHeaderSize)) {
      post(device, buffer);
      reposted = true;
      continue;
    }

    device.holders[buffer] = Holder::kReady;
    device.ready.emplace_back(buffer, length - kHeaderSize);
    arrived = true;
  }

  auto sent = false;
  while (device.transmitQueue.take(head, length)) {
    auto buffer = device.transmitHeads[head % kQueueSize];
    if (!device.owner || device.holders[buffer] != Holder::kDevice) {
      return false;
    }

    device.holders[buffer] = Holder::kDriver;
    device.free.push_back(buffer);
    sent = true;
  }

  if (reposted) {
    device.transport->notify(kReceiveQueue);
  }

  if (arrived) {
    device.received.notify();
  }

  if (sent) {
    device.freed.notify();
  }

  return true;
}

// Services the interrupt for the device's lifetime. The order is the one drivers/README.md gives:
// quiet the device, acknowledge the kernel object, then read the work.
base::Task pump(BoundDevice &device) {
  while (!device.dead) {
    auto status = co_await base::Awaitable(device.executor, device.interrupt.handle());
    if (device.dead) {
      co_return;
    }

    if (status != SystemCallError::kSuccess) {
      base::logError("Waiting for %s's interrupt failed (%ld).", device.name.c_str(),
                     static_cast<long>(status));
      shutdown(device);
      co_return;
    }

    auto raised = device.transport->interruptStatus();
    device.transport->acknowledgeInterrupt(raised);
    device.interrupt.acknowledge();

    if (raised & virtio::Transport::kInterruptConfigurationChanged) {
      setLink(device, readLink(device));
    }

    if (!collect(device)) {
      base::logError("%s completed a buffer it was not given.", device.name.c_str());
      shutdown(device);
      co_return;
    }
  }
}

// One caller's connection. Any connection can read the device's description and link; one at a
// time owns the frame path.
class EthernetService : public rpc::Ethernet::Service {
public:
  explicit EthernetService(BoundDevice &device) : device_(device) {}

  base::rpc::Handled info(InfoContext context) override {
    auto results = context.results();
    auto address = results.initAddress(sizeof(device_.address));
    memcpy(address.begin(), device_.address, sizeof(device_.address));
    results.setMtu(device_.mtu);
    results.setMaxFrame(device_.mtu + kEthernetHeader);
    results.setHeadroom(kHeaderSize);
    results.setOffloads(0);
    results.setMedium(::Ethernet::Medium::WIRED);
    context.reply();
    co_return;
  }

  base::rpc::Handled linkState(LinkStateContext context) override {
    Active call(*this);
    auto since = context.params().getSince();
    if (since == device_.linkGeneration && !ended && !device_.dead) {
      if (linkWaiting_) {
        context.fail(SystemCallError::kNotReady);
        co_return;
      }

      linkWaiting_ = true;
      while (!ended && !device_.dead && since == device_.linkGeneration) {
        co_await device_.linkChanged;
      }
      linkWaiting_ = false;
    }

    if (ended || device_.dead) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }

    context.results().setGeneration(device_.linkGeneration);
    context.results().setState(device_.link);
    context.results().setIdentity(device_.linkIdentity);
    context.results().setBitsPerSecond(0);
    context.reply();
  }

  base::rpc::Handled open(OpenContext context) override {
    if (ended || device_.dead) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }

    if (device_.owner) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }

    // Scattered pages rather than one contiguous block: each buffer is within a page, so only pages
    // need be contiguous, and a pool this size does not compete for large blocks.
    base::Pageset pool, shared;
    base::Vmar mapping;
    std::array<uintptr_t, kPoolPages> pages{};
    uint8_t *frames = nullptr;
    try {
      pool = base::Pageset::createScatter(base::systemHandle(), kPoolSize, 0, pages.data());
      shared =
          pool.duplicate(PagesetRights::kDuplicate | PagesetRights::kTransfer |
                         PagesetRights::kObserve | PagesetRights::kRead | PagesetRights::kWrite);
      mapping = base::Vmar::reserve(kCurrentAddressSpace, kPoolSize);
      frames =
          reinterpret_cast<uint8_t *>(mapping.map(pool, kPoolSize, MemoryPermissions::kReadWrite,
                                                  MemoryCache::kWriteBack, 0, mapping.start()));
    } catch (const std::exception &thrown) {
      context.fail(base::errorOf(thrown));
      co_return;
    }

    device_.owner = this;
    device_.pool = std::move(pool);
    device_.poolMapping = std::move(mapping);
    device_.frames = frames;
    for (uint32_t buffer = 0; buffer < kBuffers; ++buffer) {
      auto offset = size_t{buffer} * kBufferSize;
      device_.physical[buffer] = pages[offset / kPageSize] + offset % kPageSize;
      device_.holders[buffer] = Holder::kDriver;
    }

    for (uint32_t buffer = 0; buffer < kReceiveBuffers; ++buffer) {
      post(device_, buffer);
    }
    device_.transport->notify(kReceiveQueue);

    for (uint32_t buffer = kReceiveBuffers; buffer < kBuffers; ++buffer) {
      device_.free.push_back(buffer);
    }

    auto results = context.results();
    results.setSize(kPoolSize);
    results.setStride(kBufferSize);
    results.setBufferSize(kBufferSize);
    results.setReceiveBuffers(kReceiveBuffers);
    results.setTransmitBuffers(kTransmitBuffers);
    context.handles.pages = shared.handle();
    if (context.reply() == SystemCallError::kSuccess) {
      shared.release();
    } else {
      closeFramePath(device_);
    }
  }

  base::rpc::Handled receive(ReceiveContext context) override {
    Active call(*this);
    auto status = owned();
    if (status == SystemCallError::kSuccess && receiving_) {
      status = SystemCallError::kNotReady;
    }

    if (status == SystemCallError::kSuccess) {
      status = giveBack(context.params().getReturned());
    }

    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }

    receiving_ = true;
    while (owned() == SystemCallError::kSuccess && device_.ready.empty()) {
      co_await device_.received;
    }
    receiving_ = false;

    status = owned();
    if (status != SystemCallError::kSuccess) {
      context.fail(status == SystemCallError::kNotReady ? SystemCallError::kCanceled : status);
      co_return;
    }

    auto count = std::min<size_t>(device_.ready.size(), kMaxBatch);
    auto frames = context.results().initFrames(static_cast<unsigned>(count));
    for (size_t index = 0; index < count; ++index) {
      auto [buffer, length] = device_.ready.front();
      device_.ready.pop_front();
      device_.holders[buffer] = Holder::kClient;
      frames[index].setBuffer(buffer);
      frames[index].setOffset(kReceiveOffset);
      frames[index].setLength(length);
    }

    context.reply();
  }

  base::rpc::Handled acquire(AcquireContext context) override {
    Active call(*this);
    auto status = owned();
    auto wanted = context.params().getCount();
    if (status == SystemCallError::kSuccess && !wanted) {
      status = SystemCallError::kInvalid;
    }

    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }

    while (owned() == SystemCallError::kSuccess && device_.free.empty()) {
      co_await device_.freed;
    }

    status = owned();
    if (status != SystemCallError::kSuccess) {
      context.fail(status == SystemCallError::kNotReady ? SystemCallError::kCanceled : status);
      co_return;
    }

    auto count = std::min<size_t>(device_.free.size(), wanted);
    auto buffers = context.results().initBuffers(static_cast<unsigned>(count));
    for (size_t index = 0; index < count; ++index) {
      auto buffer = device_.free.back();
      device_.free.pop_back();
      device_.holders[buffer] = Holder::kClient;
      buffers.set(static_cast<unsigned>(index), buffer);
    }

    context.reply();
  }

  base::rpc::Handled transmit(TransmitContext context) override {
    auto status = owned();
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }

    // Every frame is checked before any is queued, so a refused call changes nothing.
    auto frames = context.params().getFrames();
    std::bitset<kBuffers> seen;
    for (auto frame : frames) {
      auto buffer = frame.getBuffer();
      auto offset = uint64_t{frame.getOffset()};
      auto length = uint64_t{frame.getLength()};
      if (buffer < kReceiveBuffers || buffer >= kBuffers || seen[buffer] ||
          device_.holders[buffer] != Holder::kClient || offset < kHeaderSize ||
          offset + length > kBufferSize || length < kEthernetHeader ||
          length > device_.mtu + kEthernetHeader) {
        context.fail(SystemCallError::kInvalid);
        co_return;
      }
      seen[buffer] = true;
    }

    // No offloads are negotiated, so the header is all zeroes: no checksum to fill in, no
    // segmentation. Written here rather than trusted from the client.
    for (auto frame : frames) {
      auto buffer = frame.getBuffer();
      auto start = frame.getOffset() - kHeaderSize;
      memset(device_.frames + size_t{buffer} * kBufferSize + start, 0, kHeaderSize);

      uint16_t head = 0;
      device_.transmitQueue.offer(device_.physical[buffer] + start, frame.getLength() + kHeaderSize,
                                  false, head);
      device_.transmitHeads[head] = buffer;
      device_.holders[buffer] = Holder::kDevice;
    }

    if (frames.size()) {
      device_.transport->notify(kTransmitQueue);
    }

    context.reply();
  }

  base::rpc::Handled release(ReleaseContext context) override {
    auto status = owned();
    if (status == SystemCallError::kSuccess) {
      status = giveBack(context.params().getBuffers());
    }

    if (status != SystemCallError::kSuccess) {
      context.fail(status);
    } else {
      context.reply();
    }
    co_return;
  }

  base::rpc::Handled close(CloseContext context) override {
    auto status = owned();
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }

    closeFramePath(device_);
    context.reply();
  }

  static void disconnected(void *state) {
    auto &service = *static_cast<EthernetService *>(state);
    service.ended = true;
    if (service.device_.owner == &service) {
      closeFramePath(service.device_);
    }

    service.device_.linkChanged.notify();
  }

  bool ended = false;
  unsigned active = 0;

private:
  struct Active {
    explicit Active(EthernetService &service) : service(service) { ++service.active; }
    ~Active() { --service.active; }
    EthernetService &service;
  };

  SystemCallError owned() const {
    if (ended || device_.dead) {
      return SystemCallError::kCanceled;
    }

    return device_.owner == this ? SystemCallError::kSuccess : SystemCallError::kNotReady;
  }

  // Takes buffers back from the client: receive buffers go back to the device, transmit buffers to
  // the free set. All are checked first, so a refused list changes nothing.
  SystemCallError giveBack(capnp::List<uint32_t>::Reader buffers) {
    std::bitset<kBuffers> seen;
    for (auto buffer : buffers) {
      if (buffer >= kBuffers || seen[buffer] || device_.holders[buffer] != Holder::kClient) {
        return SystemCallError::kInvalid;
      }
      seen[buffer] = true;
    }

    auto posted = false;
    auto freed = false;
    for (auto buffer : buffers) {
      if (buffer < kReceiveBuffers) {
        post(device_, buffer);
        posted = true;
      } else {
        device_.holders[buffer] = Holder::kDriver;
        device_.free.push_back(buffer);
        freed = true;
      }
    }

    if (posted) {
      device_.transport->notify(kReceiveQueue);
    }

    if (freed) {
      device_.freed.notify();
    }

    return SystemCallError::kSuccess;
  }

  BoundDevice &device_;
  bool linkWaiting_ = false;
  bool receiving_ = false;
};

// The manager's side: one service per connecting caller.
class DeviceServer : public rpc::DeviceProvider::Service {
public:
  DeviceServer(base::Executor &executor, BoundDevice &device)
      : executor_(executor), device_(device) {}

  base::rpc::Handled connect(ConnectContext context) override {
    base::Channel client{base::ChannelRef(context.paramHandles.client)};
    if (device_.dead) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }

    std::erase_if(callers_, [](const auto &caller) {
      return caller->server->finished() && !caller->service.active;
    });

    auto caller = std::make_unique<Caller>(device_);
    caller->channel = std::move(client);
    caller->server = std::make_unique<rpc::Ethernet::Server>(executor_, caller->channel.handle(),
                                                             caller->service);
    caller->server->onEnded(EthernetService::disconnected, &caller->service);
    caller->server->start();
    callers_.push_back(std::move(caller));
    context.reply();
    co_return;
  }

  base::rpc::Handled detach(DetachContext context) override {
    shutdown(device_);
    context.reply();
    co_return;
  }

private:
  struct Caller {
    explicit Caller(BoundDevice &device) : service(device) {}
    EthernetService service;
    base::Channel channel;
    std::unique_ptr<rpc::Ethernet::Server> server;
  };

  base::Executor &executor_;
  BoundDevice &device_;
  std::vector<std::unique_ptr<Caller>> callers_;
};

class VirtioNet : public rpc::DriverProvider::Service {
public:
  explicit VirtioNet(base::Executor &executor) : executor_(executor) {}

  base::rpc::Handled bind(BindContext context) override {
    auto description = context.params().getDevice();
    std::string name = description.getName().cStr();
    base::Channel transport{base::ChannelRef(context.paramHandles.transport)};

    // Claimed first, so every exit path closes them; a decline leaves nothing behind.
    auto device = std::make_unique<BoundDevice>(executor_);
    device->name = name;
    device->registers = base::Pageset(base::PagesetRef(
        context.paramHandles.registers,
        static_cast<size_t>(description.getRegisterOffset() + description.getRegisterSize())));
    device->interrupt = base::Interrupt{base::InterruptRef(context.paramHandles.interrupt)};
    device->dma = base::Pageset(
        base::PagesetRef(context.paramHandles.dma, static_cast<size_t>(description.getDmaSize())));
    base::Channel told{base::ChannelRef(context.paramHandles.manager)};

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
      base::rpc::Client transport(executor_, told.handle(), rpc::DeviceManager::kInterfaceId);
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

          device->regions.emplace_back(base::PagesetRef(response.handles.pages, rounded));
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

      device->interrupt = base::Interrupt{base::InterruptRef(response.handles.interrupt)};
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

    auto pair = base::Channel::create();
    device->provider = std::move(pair.first);

    servers_.push_back(std::make_unique<DeviceServer>(executor_, *device));
    device->providerServer = std::make_unique<rpc::DeviceProvider::Server>(
        executor_, device->provider.handle(), *servers_.back());
    device->providerServer->start();

    auto &mac = device->address;
    base::logInfo("Took %s: address %02x:%02x:%02x:%02x:%02x:%02x, MTU %u, link %s.", name.c_str(),
                  mac[0], mac[1], mac[2], mac[3], mac[4], mac[5], device->mtu,
                  device->link == ::Ethernet::Link::UP ? "up" : "down");

    executor_.spawn(pump(*device));

    context.handles.provider = pair.second.release();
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

    if (!configure(device)) {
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
        base::logError("No random address for %s.", device.name.c_str());
        return false;
      }
      device.address[0] = static_cast<uint8_t>((device.address[0] & ~1u) | 2u);
    }

    if (device.features & (uint64_t{1} << kFeatureMtu)) {
      device.mtu = readConfiguration16(device, kConfigurationMtu);
    }

    // The buffers hold one frame each, with no merging, so a larger MTU cannot be received.
    device.mtu = std::min(device.mtu, kBufferSize - kReceiveOffset - kEthernetHeader);

    device.link = readLink(device);
    device.linkIdentity = device.link == ::Ethernet::Link::UP ? 1 : 0;
    return true;
  }

  base::Executor &executor_;
  std::vector<std::unique_ptr<BoundDevice>> devices_;
  std::vector<std::unique_ptr<DeviceServer>> servers_;
};

// Called by the Loader when the Device Manager opens the name this process declares.
class ProviderImplementation : public rpc::Provider::Service {
public:
  ProviderImplementation(base::Executor &executor, VirtioNet &driver)
      : executor_(executor), driver_(driver) {}

  base::rpc::Handled connect(ConnectContext context) override {
    auto server = std::make_unique<rpc::DriverProvider::Server>(
        executor_, context.paramHandles.client, driver_);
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
  rpc::Provider::Server server(executor, provider, answering);
  server.start();

  executor.run();

  base::logError("Executor returned unexpectedly.");
  return 1;
}

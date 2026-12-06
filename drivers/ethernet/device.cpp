/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Ethernet device class
 *   Desktop Drivers
 **********************************************************/
#include "device.h"

#include <algorithm>
#include <base/error.h>
#include <base/handle.h>
#include <base/log.h>
#include <base/process.h>
#include <base/rpc/server.h>
#include <cstring>
#include <ethernet.rpc.h>
#include <string_view>

namespace desktop::ethernet {
namespace {
constexpr size_t kPageSize = 0x1000;

// What one receive reply carries at most, so a reply stays small when frames have piled up.
constexpr uint32_t kMaxBatch = 32;

// How much later than kStallAfter a check may run, so its timer can share a wakeup.
constexpr auto kWatchSlack = std::chrono::seconds(1);

// Transmit stalls reported in full before only every hundredth is.
constexpr uint64_t kReportedStalls = 10;

long long secondsSince(std::chrono::steady_clock::time_point then) {
  return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - then)
      .count();
}
} // namespace

// One caller's connection. Any connection can read the device's description and link; one at a
// time owns the frame path.
class Service : public rpc::Ethernet::Service {
public:
  explicit Service(Device &device) : device_(device) {}

  base::rpc::Handled info(InfoContext context) override {
    auto results = context.results();
    auto address = results.initAddress(sizeof(device_.address));
    memcpy(address.begin(), device_.address, sizeof(device_.address));
    results.setMtu(device_.mtu);
    results.setMaxFrame(device_.mtu + kHeaderSize);
    results.setHeadroom(device_.layout_.headroom);
    results.setOffloads(0);
    results.setMedium(device_.medium);
    context.reply();
    co_return;
  }

  base::rpc::Handled linkState(LinkStateContext context) override {
    auto since = context.params().getSince();
    if (since == device_.linkGeneration_ && !ended && !device_.dead_) {
      if (linkWaiting_) {
        context.fail(SystemCallError::kNotReady);
        co_return;
      }

      linkWaiting_ = true;
      while (!ended && !device_.dead_ && since == device_.linkGeneration_) {
        co_await device_.linkChanged_;
      }
      linkWaiting_ = false;
    }

    if (ended || device_.dead_) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }

    context.results().setGeneration(device_.linkGeneration_);
    context.results().setState(device_.link_);
    context.results().setIdentity(device_.linkIdentity_);
    context.results().setBitsPerSecond(device_.bitsPerSecond_);
    context.reply();
  }

  base::rpc::Handled open(OpenContext context) override {
    if (ended || device_.dead_) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }

    if (device_.owner_) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }

    // Scattered pages rather than one contiguous block: each buffer is within a page, so only pages
    // need be contiguous, and a pool this size does not compete for large blocks.
    auto size = device_.poolSize();
    base::Pageset pool, shared;
    base::Vmar mapping;
    std::vector<uint64_t> pages(size / kPageSize);
    uint8_t *frames = nullptr;
    try {
      if (device_.access.valid()) {
        pool = device_.access.allocate(size, 0, pages.data(), kPagesetRevocable);
      } else {
        pool = base::Pageset::create(size, kPagesetRevocable);
        pool.alloc(0, size);
      }
      shared =
          pool.duplicate(PagesetRights::kDuplicate | PagesetRights::kTransfer |
                         PagesetRights::kObserve | PagesetRights::kRead | PagesetRights::kWrite);
      mapping = base::Vmar::reserve(kCurrentAddressSpace, size);
      frames = reinterpret_cast<uint8_t *>(mapping.map(
          pool, size, MemoryPermissions::kReadWrite, MemoryCache::kWriteBack, 0, mapping.start()));
    } catch (const std::exception &thrown) {
      context.fail(base::errorOf(thrown));
      co_return;
    }

    auto &layout = device_.layout_;
    device_.owner_ = this;
    device_.pool_ = std::move(pool);
    device_.poolMapping_ = std::move(mapping);
    device_.frames_ = frames;
    for (uint32_t buffer = 0; buffer < device_.buffers(); ++buffer) {
      auto offset = size_t{buffer} * layout.bufferSize;
      device_.physical_[buffer] = pages[offset / kPageSize] + offset % kPageSize;
      device_.holders_[buffer] = Device::Holder::kDriver;
    }

    for (uint32_t buffer = 0; buffer < layout.receiveBuffers; ++buffer) {
      device_.offer(buffer);
    }
    device_.posted();

    for (uint32_t buffer = layout.receiveBuffers; buffer < device_.buffers(); ++buffer) {
      device_.free_.push_back(buffer);
    }

    if (!device_.opened()) {
      device_.closeFramePath();
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }

    auto results = context.results();
    results.setStride(layout.bufferSize);
    results.setBufferSize(layout.bufferSize);
    results.setReceiveBuffers(layout.receiveBuffers);
    results.setTransmitBuffers(layout.transmitBuffers);
    context.handles.pages = std::move(shared);
    if (context.reply() != SystemCallError::kSuccess) {
      device_.closeFramePath();
    }
  }

  base::rpc::Handled receive(ReceiveContext context) override {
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
    while (owned() == SystemCallError::kSuccess && device_.ready_.empty()) {
      co_await device_.received_;
    }
    receiving_ = false;

    status = owned();
    if (status != SystemCallError::kSuccess) {
      context.fail(status == SystemCallError::kNotReady ? SystemCallError::kCanceled : status);
      co_return;
    }

    auto count = std::min<size_t>(device_.ready_.size(), kMaxBatch);
    auto frames = context.results().initFrames(static_cast<unsigned>(count));
    for (size_t index = 0; index < count; ++index) {
      auto [buffer, length] = device_.ready_.front();
      device_.ready_.pop_front();
      device_.holders_[buffer] = Device::Holder::kClient;
      frames[index].setBuffer(buffer);
      frames[index].setOffset(device_.layout_.receiveOffset);
      frames[index].setLength(length);
    }

    context.results().setOverruns(device_.overruns_);

    device_.takenCount_ += count;
    if (device_.receiveStalled_) {
      device_.receiveStalled_ = false;
      base::logInfo("%s's client is taking received frames again, after %lld s.",
                    device_.name_.c_str(), secondsSince(device_.receiveStalledSince_));
    }

    context.reply();
  }

  base::rpc::Handled acquire(AcquireContext context) override {
    auto status = owned();
    auto wanted = context.params().getCount();
    if (status == SystemCallError::kSuccess && !wanted) {
      status = SystemCallError::kInvalid;
    }

    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }

    while (owned() == SystemCallError::kSuccess && device_.free_.empty()) {
      co_await device_.freed_;
    }

    status = owned();
    if (status != SystemCallError::kSuccess) {
      context.fail(status == SystemCallError::kNotReady ? SystemCallError::kCanceled : status);
      co_return;
    }

    auto count = std::min<size_t>(device_.free_.size(), wanted);
    auto buffers = context.results().initBuffers(static_cast<unsigned>(count));
    for (size_t index = 0; index < count; ++index) {
      auto buffer = device_.free_.back();
      device_.free_.pop_back();
      device_.holders_[buffer] = Device::Holder::kClient;
      buffers.set(static_cast<unsigned>(index), buffer);
    }

    context.reply();
  }

  base::rpc::Handled transmit(TransmitContext context) override {
    while (device_.suspended_ && !ended && !device_.dead_) {
      co_await device_.resumed_;
    }

    auto status = owned();
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }

    // Every frame is checked before any is queued, so a refused call changes nothing.
    auto &layout = device_.layout_;
    auto frames = context.params().getFrames();
    std::vector<bool> seen(device_.buffers());
    for (auto frame : frames) {
      auto buffer = frame.getBuffer();
      auto offset = uint64_t{frame.getOffset()};
      auto length = uint64_t{frame.getLength()};
      if (buffer < layout.receiveBuffers || buffer >= device_.buffers() || seen[buffer] ||
          device_.holders_[buffer] != Device::Holder::kClient || offset < layout.headroom ||
          offset + length > layout.bufferSize || length < kHeaderSize ||
          length > device_.mtu + kHeaderSize) {
        context.fail(SystemCallError::kInvalid);
        co_return;
      }
      seen[buffer] = true;
    }

    // A device asleep drops what it is given, as a network may drop any frame.
    if (device_.asleep_) {
      for (auto frame : frames) {
        auto buffer = frame.getBuffer();
        device_.holders_[buffer] = Device::Holder::kDriver;
        device_.free_.push_back(buffer);
      }
      if (frames.size()) {
        device_.freed_.notify();
      }
      context.reply();
      co_return;
    }

    for (auto frame : frames) {
      auto buffer = frame.getBuffer();
      device_.holders_[buffer] = Device::Holder::kDevice;
      device_.send(buffer, device_.physical_[buffer], frame.getOffset(), frame.getLength());
    }

    // Counted before sent(), since a driver that copies frames, as a radio does, completes them
    // there.
    if (frames.size()) {
      device_.inFlight_ += frames.size();
      device_.sent();
      if (device_.inFlight_) {
        device_.armWatch();
      }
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

  // Any connection may ask, as for info: the control half carries no frames.
  base::rpc::Handled wireless(WirelessContext context) override {
    if (ended || device_.dead_) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }

    auto control = device_.openWireless();
    if (!control.valid()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    context.handles.control = std::move(control);
    context.reply();
  }

  base::rpc::Handled close(CloseContext context) override {
    auto status = owned();
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }

    device_.closeFramePath();
    context.reply();
  }

  static void disconnected(void *state) {
    auto &service = *static_cast<Service *>(state);
    service.ended = true;
    if (service.device_.owner_ == &service) {
      service.device_.closeFramePath();
    }

    service.device_.linkChanged_.notify();
  }

  // Whether a receive call is waiting for frames.
  bool receiving() const { return receiving_; }

  bool ended = false;

  // The server answering this connection, set once it exists.
  rpc::Ethernet::Server *server = nullptr;

private:
  SystemCallError owned() const {
    if (ended || device_.dead_) {
      return SystemCallError::kCanceled;
    }

    return device_.owner_ == this ? SystemCallError::kSuccess : SystemCallError::kNotReady;
  }

  // Takes buffers back from the client: receive buffers go back to the device, transmit buffers to
  // the free set. All are checked first, so a refused list changes nothing.
  SystemCallError giveBack(capnp::List<uint32_t>::Reader buffers) {
    std::vector<bool> seen(device_.buffers());
    for (auto buffer : buffers) {
      if (buffer >= device_.buffers() || seen[buffer] ||
          device_.holders_[buffer] != Device::Holder::kClient) {
        return SystemCallError::kInvalid;
      }
      seen[buffer] = true;
    }

    auto posted = false;
    auto freed = false;
    for (auto buffer : buffers) {
      if (buffer < device_.layout_.receiveBuffers) {
        device_.offer(buffer);
        posted = true;
      } else {
        device_.holders_[buffer] = Device::Holder::kDriver;
        device_.free_.push_back(buffer);
        freed = true;
      }
    }

    if (posted) {
      device_.posted();
    }

    if (freed) {
      device_.freed_.notify();
    }

    return SystemCallError::kSuccess;
  }

  Device &device_;
  bool linkWaiting_ = false;
  bool receiving_ = false;
};

// The manager's side: one service per connecting caller.
class Device::Provider : public rpc::DeviceProvider::Service {
public:
  explicit Provider(Device &device) : device_(device) {}

  base::rpc::Handled connect(ConnectContext context) override {
    base::Channel client = context.paramHandles.client.take();
    if (device_.dead_) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }

    if (std::string_view(context.params().getClass().cStr()) == "sensors") {
      if (!device_.serveSensors) {
        context.fail(SystemCallError::kNotFound);
        co_return;
      }
      device_.serveSensors(std::move(client));
      context.reply();
      co_return;
    }

    // Callers that have gone, with no call still being answered.
    std::erase_if(callers_, [](const auto &caller) {
      return caller->server->finished() && caller->server->idle();
    });

    auto caller = std::make_unique<Caller>(device_);
    caller->server = std::make_unique<rpc::Ethernet::Server>(device_.executor_, std::move(client),
                                                             caller->service);
    caller->server->onEnded(ethernet::Service::disconnected, &caller->service);
    caller->service.server = caller->server.get();
    caller->server->start();
    callers_.push_back(std::move(caller));
    context.reply();
    co_return;
  }

  base::rpc::Handled detach(DetachContext context) override {
    device_.shutdown();
    context.reply();
    co_return;
  }

  base::rpc::Handled prepareToStop(PrepareToStopContext context) override {
    if (device_.dead_ || !co_await device_.prepareToStop()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    context.reply();
  }

  base::rpc::Handled suspend(SuspendContext context) override {
    if (!co_await device_.suspend()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    context.reply();
  }

  base::rpc::Handled resume(ResumeContext context) override {
    if (!co_await device_.resume()) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }
    context.reply();
  }

private:
  struct Caller {
    explicit Caller(Device &device) : service(device) {}
    ethernet::Service service;
    std::unique_ptr<rpc::Ethernet::Server> server;
  };

  Device &device_;
  std::vector<std::unique_ptr<Caller>> callers_;
};

Device::Device(base::Executor &executor, std::string name, Layout layout)
    : executor_(executor), name_(std::move(name)), layout_(layout), linkChanged_(executor),
      physical_(buffers()), holders_(buffers()), received_(executor), freed_(executor),
      resumed_(executor), watchTimer_(base::Timer::create()), watchWanted_(executor) {}

// A dead device has nothing to keep, and wakes as dead as it slept.
base::Async<bool> Device::suspend() {
  if (dead_) {
    co_return true;
  }

  if (!co_await suspendDevice()) {
    co_return false;
  }

  suspended_ = true;
  takeBackTransmit();
  co_return true;
}

base::Async<bool> Device::resume() {
  suspended_ = false;
  if (dead_) {
    resumed_.notify();
    co_return true;
  }

  auto started = co_await resumeDevice();
  if (started && owner_) {
    started = repostReceive();
  }

  if (!started) {
    base::logError("%s did not start again after waking.", name_.c_str());
    shutdown();
  }

  resumed_.notify();
  co_return started;
}

void Device::enterSleep() {
  asleep_ = true;
  takeBackTransmit();
}

bool Device::leaveSleep() {
  asleep_ = false;
  if (dead_) {
    return false;
  }

  auto started = !owner_ || repostReceive();
  if (!started) {
    base::logError("%s did not start again after sleeping.", name_.c_str());
    shutdown();
  }
  return started;
}

bool Device::restart() {
  if (dead_ || !owner_ || asleep_ || suspended_) {
    return false;
  }

  takeBackTransmit();
  if (!repostReceive()) {
    base::logError("%s did not start again after a reset.", name_.c_str());
    shutdown();
    return false;
  }
  return true;
}

void Device::takeBackTransmit() {
  auto freed = false;
  for (auto buffer = layout_.receiveBuffers; buffer < buffers(); ++buffer) {
    if (holders_[buffer] == Holder::kDevice) {
      holders_[buffer] = Holder::kDriver;
      free_.push_back(buffer);
      freed = true;
    }
  }
  inFlight_ = 0;

  if (freed) {
    freed_.notify();
  }
}

bool Device::repostReceive() {
  for (uint32_t buffer = 0; buffer < layout_.receiveBuffers; ++buffer) {
    if (holders_[buffer] == Holder::kDevice) {
      post(buffer, physical_[buffer] + layout_.receiveOffset);
    }
  }
  posted();
  return opened();
}

Device::~Device() = default;

base::Channel Device::serve() {
  auto pair = base::Channel::create();
  server_ = std::make_unique<Provider>(*this);
  providerServer_ =
      std::make_unique<rpc::DeviceProvider::Server>(executor_, std::move(pair.first), *server_);
  providerServer_->start();
  executor_.spawn(watch());
  return std::move(pair.second);
}

// Waits while nothing is outstanding, so an idle device arms no timer. A device is never destroyed
// while its driver runs; the timer's handle closing with it ends the wait with kCanceled, and the
// loop then touches nothing.
base::Task Device::watch() {
  for (;;) {
    while (!watching_ && !dead_) {
      co_await watchWanted_;
    }
    if (dead_) {
      co_return;
    }

    auto status = co_await base::Awaitable(executor_, watchTimer_.handle());
    if (status != SystemCallError::kSuccess || dead_) {
      co_return;
    }
    check();
  }
}

void Device::armWatch() {
  if (watching_ || dead_) {
    return;
  }

  snapshot_ = {.sent = sentCount_,
               .taken = takenCount_,
               .linkGeneration = linkGeneration_,
               .sending = inFlight_ > 0,
               .waiting = !ready_.empty(),
               .at = std::chrono::steady_clock::now()};
  try {
    watchTimer_.setAfter(kStallAfter, kWatchSlack);
  } catch (const std::exception &thrown) {
    base::logWarning("%s cannot watch its frames: %s.", name_.c_str(), thrown.what());
    return;
  }
  watching_ = true;
  watchWanted_.notify();
}

// A stall is something that waited at the last check and is still waiting now, with nothing having
// moved in between: frames the device held with none finished, while the link stayed up, or frames
// ready with none taken.
void Device::check() {
  watching_ = false;
  auto open = owner_ && !dead_ && !suspended_ && !asleep_;
  auto sending = open && inFlight_ > 0;
  auto waiting = open && !ready_.empty();
  auto held = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() -
                                                               snapshot_.at)
                  .count();

  if (sending && snapshot_.sending && sentCount_ == snapshot_.sent &&
      link_ == ::Ethernet::Link::UP && linkGeneration_ == snapshot_.linkGeneration) {
    ++transmitChecks_;
    if (!transmitStalled_) {
      transmitStalled_ = true;
      transmitStalledSince_ = snapshot_.at;
      ++transmitStalls_;
      if (transmitStalls_ <= kReportedStalls || transmitStalls_ % 100 == 0) {
        base::logWarning("%s has held %u frame(s) for %lld s without finishing any (stall %llu).",
                         name_.c_str(), inFlight_, held,
                         static_cast<unsigned long long>(transmitStalls_));
      }
    }

    transmitStalled(transmitChecks_);
    open = owner_ && !dead_ && !suspended_ && !asleep_;
    sending = open && inFlight_ > 0;
    waiting = open && !ready_.empty();
  }

  if (waiting && snapshot_.waiting && takenCount_ == snapshot_.taken && !receiveStalled_) {
    receiveStalled_ = true;
    receiveStalledSince_ = snapshot_.at;

    // Whether the client has stopped asking, or its calls are not being read here.
    uint32_t signals = 0;
    auto unread = owner_->server &&
                  base::objectSignals(owner_->server->transport().channel(), &signals) ==
                      SystemCallError::kSuccess &&
                  (signals & kSignalReady);
    base::logWarning("%s has had %zu received frame(s) waiting %lld s for its client, which has "
                     "not asked for them%s.",
                     name_.c_str(), ready_.size(), held,
                     unread ? "; calls from it wait unread on its channel" : "");
  }

  if (sending || waiting) {
    armWatch();
  }
}

void Device::offer(uint32_t index) {
  holders_[index] = Holder::kDevice;
  post(index, physical_[index] + layout_.receiveOffset);
}

bool Device::completeReceive(uint32_t buffer, uint32_t length) {
  if (!owner_ || buffer >= layout_.receiveBuffers || holders_[buffer] != Holder::kDevice) {
    return false;
  }

  holders_[buffer] = Holder::kReady;
  ready_.emplace_back(buffer, length);
  received_.notify();
  if (!owner_->receiving()) {
    armWatch();
  }
  return true;
}

bool Device::completeTransmit(uint32_t buffer) {
  if (!owner_ || buffer < layout_.receiveBuffers || buffer >= buffers() ||
      holders_[buffer] != Holder::kDevice) {
    return false;
  }

  holders_[buffer] = Holder::kDriver;
  free_.push_back(buffer);
  freed_.notify();
  --inFlight_;
  ++sentCount_;
  if (transmitStalled_) {
    transmitStalled_ = false;
    transmitChecks_ = 0;
    base::logInfo("%s is sending again, after %lld s.", name_.c_str(),
                  secondsSince(transmitStalledSince_));
  }
  return true;
}

bool Device::repost(uint32_t buffer) {
  if (!owner_ || buffer >= layout_.receiveBuffers || holders_[buffer] != Holder::kDevice) {
    return false;
  }

  post(buffer, physical_[buffer] + layout_.receiveOffset);
  return true;
}

void Device::startLink(::Ethernet::Link link, uint64_t bitsPerSecond) {
  link_ = link;
  bitsPerSecond_ = bitsPerSecond;
  linkIdentity_ = link == ::Ethernet::Link::UP ? 1 : 0;
}

void Device::setLink(::Ethernet::Link link, uint64_t bitsPerSecond) {
  if (link_ == link && bitsPerSecond_ == bitsPerSecond) {
    return;
  }

  if (link != link_ && link == ::Ethernet::Link::UP) {
    ++linkIdentity_;
  }

  link_ = link;
  bitsPerSecond_ = bitsPerSecond;
  if (!++linkGeneration_) {
    ++linkGeneration_;
  }

  linkChanged_.notify();
}

void Device::renewLink() {
  if (link_ != ::Ethernet::Link::UP) {
    return;
  }

  ++linkIdentity_;
  if (!++linkGeneration_) {
    ++linkGeneration_;
  }

  linkChanged_.notify();
}

void Device::closeFramePath() {
  if (!owner_) {
    return;
  }

  owner_ = nullptr;
  ready_.clear();
  free_.clear();
  inFlight_ = 0;
  transmitStalled_ = false;
  receiveStalled_ = false;
  transmitChecks_ = 0;

  if (!dead_ && !reclaim()) {
    halt();
    dead_ = true;
  }

  poolMapping_ = {};
  frames_ = nullptr;
  if (pool_.valid()) {
    // A working device can be opened again, with a new pool each time, so the owner that closed
    // must not keep the old one's memory. A device gone or failed is never opened again, and its
    // owner, not yet told, may be writing a frame or reading one lwIP still holds: revoking would
    // turn that into a fault in the owner's process.
    if (!dead_) {
      pool_.revoke();
    }

    // The device is stopped, by reclaim or halt, so it no longer needs the memory.
    if (access.valid()) {
      try {
        access.unmap(pool_);
      } catch (const std::exception &thrown) {
        base::logError("%s's frame pool could not be released: %s.", name_.c_str(), thrown.what());
      }
    }
    pool_ = {};
  }

  received_.notify();
  freed_.notify();
}

void Device::shutdown() {
  if (dead_) {
    return;
  }

  dead_ = true;
  halt();
  closeFramePath();
  linkChanged_.notify();
}
} // namespace desktop::ethernet

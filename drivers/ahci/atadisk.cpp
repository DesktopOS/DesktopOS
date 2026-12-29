/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   ATA disk driver
 *   Desktop Drivers
 **********************************************************/
#include "../block/buffers.h"
#include "../block/discards.h"
#include "../block/transfers.h"
#include "../block/window.h"

#include <algorithm>
#include <ata.capnp.h>
#include <ata.rpc.h>
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/system/time.h>
#include <base/timer.h>
#include <base/vmar.h>
#include <base/waiters.h>
#include <block.capnp.h>
#include <block.rpc.h>
#include <cstdint>
#include <cstring>
#include <device.capnp.h>
#include <device.rpc.h>
#include <limits>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <vector>

namespace desktop::ata_disk {
namespace {
constexpr size_t kPageSize = 0x1000;
constexpr size_t kIdentifyLength = 512;

// The commands used. Everything uses DMA: the controller below is AHCI, whose engine has no
// programmed I/O data path.
constexpr uint8_t kCommandReadDma = 0xc8;
constexpr uint8_t kCommandWriteDma = 0xca;
constexpr uint8_t kCommandReadDmaExtended = 0x25;
constexpr uint8_t kCommandWriteDmaExtended = 0x35;
constexpr uint8_t kCommandFlushCache = 0xe7;
constexpr uint8_t kCommandFlushCacheExtended = 0xea;
constexpr uint8_t kCommandIdentify = 0xec;
constexpr uint8_t kCommandStandbyImmediate = 0xe0;
constexpr uint8_t kCommandDataSetManagement = 0x06;

// DATA SET MANAGEMENT's TRIM function, in the features register. The command reads a list of
// ranges, each eight bytes: a 48-bit first sector and a 16-bit sector count, and a range of no
// sectors is ignored. One 512-byte block of them is sent, which every device that supports TRIM
// accepts; IDENTIFY word 105 can allow more, which is not read.
constexpr uint16_t kDataSetTrim = 1;
constexpr size_t kTrimListLength = 512;
constexpr size_t kTrimRanges = kTrimListLength / sizeof(uint64_t);
constexpr uint64_t kTrimRangeSectors = 0xffff;

// What the machine stopping asks of a disk: its cache flushed, then STANDBY IMMEDIATE, which parks
// a hard disk's heads so it does not count the power going as an emergency retract. A disk in
// standby wakes by itself on the next command that touches the medium, which for a hard disk means
// spinning up, so that command and the standby itself are allowed thirty seconds rather than five.
constexpr uint32_t kMediumTimeoutMilliseconds = 30 * 1000;

// Services page code in from volumes until the power goes, so a disk put in standby may be woken.
// For this long after being prepared it is put back once idle for kRestandbyDelay; a stop that has
// not happened by then has failed. The same rule the NVMe driver follows.
constexpr uint64_t kStoppingWindow = 30ull * 1000 * 1000;
constexpr uint64_t kRestandbyDelay = 50 * 1000;

// The drive/head register. Addressing is always linear rather than cylinder-based; the low four
// bits hold the top of a 28-bit address and are zero for a 48-bit one.
constexpr uint8_t kDeviceLinear = 1 << 6;

// The 28-bit command range and per-command limit. A 48-bit command's count is 16 bits with zero
// meaning 65536, but the controller's buffer limits transfers long before that.
constexpr uint64_t kSmallAddressLimit = uint64_t{1} << 28;
constexpr uint32_t kSmallSectorLimit = 256;

// The IDENTIFY DEVICE words read: 256 little-endian words, numbered as in the specification.
constexpr size_t kIdentifyConfiguration = 0;
constexpr size_t kIdentifyCapabilities = 49;
constexpr size_t kIdentifyCommandsSupported1 = 82;
constexpr size_t kIdentifySmallSectors = 60;
constexpr size_t kIdentifyCommandsSupported2 = 83;
constexpr size_t kIdentifyCommandsEnabled1 = 85;
constexpr size_t kIdentifyCommandsEnabled2 = 86;
constexpr size_t kIdentifyLargeSectors = 100;
constexpr size_t kIdentifySectorSize = 106;
constexpr size_t kIdentifySectorWords = 117;
constexpr size_t kIdentifyModel = 27;
constexpr size_t kIdentifyModelWords = 20;
constexpr size_t kIdentifyDataSetManagement = 169;

constexpr uint16_t kConfigurationNotAta = 1 << 15;
constexpr uint16_t kCapabilityLinear = 1 << 9;
constexpr uint16_t kSupportsPowerManagement = 1 << 3;
constexpr uint16_t kSupportsWriteCache = 1 << 5;
constexpr uint16_t kSupportsLargeAddress = 1 << 10;
constexpr uint16_t kSupportsFlush = 1 << 12;
constexpr uint16_t kSupportsFlushExtended = 1 << 13;
constexpr uint16_t kSupportsTrim = 1 << 0;

// Word 106 is only valid when its top two bits read as one and zero.
constexpr uint16_t kSectorSizeValidMask = 0xc000;
constexpr uint16_t kSectorSizeValid = 0x4000;
constexpr uint16_t kSectorSizeLarge = 1 << 12;

uint64_t now() {
  uint64_t nanoseconds = 0;
  (void)base::clockGet(Clock::kMonotonic, &nanoseconds);
  return nanoseconds / 1000;
}

size_t alignUp(size_t value, size_t alignment) {
  return (value + alignment - 1) & ~(alignment - 1);
}

uint16_t word(const uint8_t *identify, size_t index) {
  return static_cast<uint16_t>(identify[index * 2] | (uint16_t{identify[index * 2 + 1]} << 8));
}

// IDENTIFY strings are ASCII in big-endian words, padded with spaces.
std::string text(const uint8_t *identify, size_t index, size_t words) {
  std::string result;
  for (size_t at = 0; at < words; ++at) {
    auto value = word(identify, index + at);
    result.push_back(static_cast<char>(value >> 8));
    result.push_back(static_cast<char>(value & 0xff));
  }

  while (!result.empty() && (result.back() == ' ')) {
    result.pop_back();
  }

  for (auto &character : result) {
    if ((character < 0x20) || (character > 0x7e)) {
      character = '?';
    }
  }

  return result;
}
} // namespace

struct BoundDevice {
  std::string name;
  std::string model;
  bool online = true;

  uint32_t blockSize = 0;
  uint64_t blockCount = 0;
  uint32_t maximumTransfer = 0;
  bool largeAddress = false;

  // How to flush this device's cache: the command to send, or none. `volatileCache` distinguishes
  // the two reasons for having none: a device with nothing to make durable, and one holding writes
  // that cannot be told to flush them.
  uint8_t flushCommand = 0;
  bool volatileCache = false;

  // Whether STANDBY IMMEDIATE is available: every device with the power management feature set.
  bool standbySupported = false;

  // Whether discard sends TRIM, which takes a 48-bit device. The list of ranges goes through a
  // buffer the controller lent at bind, mapped here, which `trimLock` keeps to one command at a
  // time: the controller copies it only once the command reaches the port.
  bool trims = false;
  uint32_t trimBuffer = 0;
  base::Pageset trimPages;
  base::Vmar trimMapping;
  uint64_t *trimList = nullptr;
  std::unique_ptr<base::AsyncMutex> trimLock;

  // Set once the disk has been prepared for the machine stopping, and cleared by the next command,
  // which wakes it. `stoppingUntil` ends the window in which it is prepared again once idle; zero
  // until the machine starts stopping. `commands` and `outstanding` are how the idle check knows.
  bool prepared = false;
  uint64_t stoppingUntil = 0;
  bool restandbying = false;
  bool stoppingAnnounced = false;
  uint64_t commands = 0;
  uint32_t outstanding = 0;
  base::Executor *executor = nullptr;

  // Set between suspend and resume. A caller's command arriving meanwhile waits in `resumed`, and
  // suspend waits in `idle` for the outstanding ones. Created with the executor, at bind.
  bool suspended = false;
  std::unique_ptr<base::Waiters> resumed;
  std::unique_ptr<base::Waiters> idle;

  std::unique_ptr<base::rpc::Client> portTransport;
  std::unique_ptr<rpc::AtaPort::Client> port;

  std::unique_ptr<rpc::DeviceProvider::Server> providerServer;
};

base::Async<bool> prepare(BoundDevice &device, bool announce);

// Around every command from a caller: a disk that was prepared is woken by this one, which is given
// time to spin up, and once the disk is idle again during the stopping window it is prepared again.
uint32_t beginCommand(BoundDevice &device) {
  auto allowed = device.prepared ? kMediumTimeoutMilliseconds : 0;
  device.prepared = false;
  ++device.commands;
  ++device.outstanding;
  return allowed;
}

base::Task restandby(BoundDevice &device) {
  auto timer = base::Timer::create();
  for (;;) {
    auto seen = device.commands;
    timer.setAfter(std::chrono::microseconds(kRestandbyDelay));
    (void)co_await base::Awaitable(*device.executor, timer.handle());

    if (!device.online || device.prepared || (now() >= device.stoppingUntil)) {
      break;
    }

    if ((seen == device.commands) && !device.outstanding) {
      (void)co_await prepare(device, false);
      break;
    }
  }

  device.restandbying = false;
}

void endCommand(BoundDevice &device) {
  --device.outstanding;
  if (!device.outstanding) {
    device.idle->notify();
  }
  if (device.stoppingUntil && !device.restandbying && (now() < device.stoppingUntil)) {
    device.restandbying = true;
    device.executor->spawn(restandby(device));
  }
}

// Flushes the cache and puts the disk in standby. A disk already prepared, with no command since,
// is left alone. The first time is logged at info; the repeats the stopping window brings, at
// debug.
base::Async<bool> prepare(BoundDevice &device, bool announce) {
  if (!device.online || device.prepared) {
    co_return device.prepared;
  }

  if (device.flushCommand) {
    auto request = device.port->commandRequest();
    request.setCommand(device.flushCommand);
    request.setDevice(kDeviceLinear);
    auto response = co_await request.send();
    if (!response.ok()) {
      base::logError("%s failed a cache flush before stopping with %ld.", device.name.c_str(),
                     static_cast<long>(response.status()));
      co_return false;
    }
  }

  if (device.standbySupported) {
    auto request = device.port->commandRequest();
    request.setCommand(kCommandStandbyImmediate);
    request.setTimeoutMilliseconds(kMediumTimeoutMilliseconds);
    auto response = co_await request.send();
    if (!response.ok()) {
      base::logError("%s refused STANDBY IMMEDIATE with %ld.", device.name.c_str(),
                     static_cast<long>(response.status()));
      co_return false;
    }
  }

  // A command sent while these were outstanding woke the disk again; the idle check puts it back.
  if (!device.outstanding) {
    device.prepared = true;
    base::log(announce ? base::LogLevel::kInfo : base::LogLevel::kDebug,
              "%s is in standby for the machine stopping.", device.name.c_str());
  }
  co_return device.prepared;
}

// Returns buffers to the controller once the caller they were lent to has gone. Takes the ids by
// value, since the caller's service may be destroyed before this finishes.
base::Task releaseLent(BoundDevice &device, std::vector<uint32_t> ids) {
  for (auto id : ids) {
    if (!device.online) {
      co_return;
    }

    auto request = device.port->releaseRequest();
    request.setBuffer(id);
    (void)co_await request.send();
  }
}

// The service a caller gets when it opens the disk.
//
// No serialization or buffer of its own. A command occupies the port's task file registers until
// the device releases them, so the controller already admits one at a time. The caller's buffers
// are the controller's, lent on, so a transfer names one and nothing is copied here.
class BlockService : public rpc::Block::Service {
public:
  BlockService(BoundDevice &device, block::Opener open, block::Window window)
      : device_(device), open_(std::move(open)), window_(std::move(window)) {}

  // Allocated by the controller, which maps it, and lent on to the caller. Block's limits are
  // applied here, since the controller's connection is shared by every caller of this disk. A
  // buffer is counted from when it is asked for, so allocations awaiting the controller at once
  // cannot together pass the limits.
  base::rpc::Handled allocate(AllocateContext context) override {
    auto size = context.params().getSize();
    if (!size) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }

    if (size > block::kLargestBuffer) {
      context.fail(SystemCallError::kOutOfBounds);
      co_return;
    }

    auto rounded = alignUp(size, kPageSize);
    if ((counted_ >= block::kMostBuffers) || (rounded > block::kMostBytes - bytes_)) {
      context.fail(SystemCallError::kOutOfBounds);
      co_return;
    }

    if (!device_.online) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }

    ++counted_;
    bytes_ += rounded;

    auto request = device_.port->allocateRequest();
    request.setSize(size);
    auto response = co_await request.send();
    if (!response.ok() || ended_) {
      --counted_;
      bytes_ -= rounded;
      if (response.ok()) {
        executor().spawn(releaseLent(device_, {response.results().getBuffer()}));
      }
      context.fail(!device_.online || ended_ ? SystemCallError::kCanceled : response.status());
      co_return;
    }

    auto id = response.results().getBuffer();
    lent_.push_back({id, rounded});
    context.results().setBuffer(id);
    context.handles.pages = response.handles.pages.take();
    context.reply();
    co_return;
  }

  // Forgotten here first, so no transfer of this caller's can name it once this begins.
  base::rpc::Handled release(ReleaseContext context) override {
    auto id = context.params().getBuffer();
    auto found =
        std::find_if(lent_.begin(), lent_.end(), [id](const Lent &lent) { return lent.id == id; });
    if (found == lent_.end()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    --counted_;
    bytes_ -= found->size;
    lent_.erase(found);

    if (!device_.online) {
      context.reply();
      co_return;
    }

    auto request = device_.port->releaseRequest();
    request.setBuffer(id);
    (void)co_await request.send();
    context.reply();
    co_return;
  }

  // The caller went: its buffers go back to the controller, and the windows it opened close.
  static void ended(void *state) {
    auto &service = *static_cast<BlockService *>(state);
    service.ended_ = true;
    service.opened_.closeAll();
    service.window_.ended();

    std::vector<uint32_t> ids;
    for (const auto &lent : service.lent_) {
      ids.push_back(lent.id);
    }
    service.lent_.clear();
    if (!ids.empty()) {
      service.executor().spawn(releaseLent(service.device_, std::move(ids)));
    }
  }

  base::rpc::Handled info(InfoContext context) override {
    if (!device_.online || (window_.usable() != SystemCallError::kSuccess)) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }

    context.results().setBlockSize(device_.blockSize);
    context.results().setBlockCount(window_.blocks(device_.blockCount));
    context.results().setReadOnly(window_.readOnly());
    context.results().setMedium(::Medium::ATA);
    context.results().setModel(device_.model.c_str());
    context.results().setDiscards(device_.trims && !window_.readOnly());
    context.results().setMaximumTransfer(
        device_.largeAddress
            ? device_.maximumTransfer
            : std::min(device_.maximumTransfer, kSmallSectorLimit * device_.blockSize));
    context.reply();
    co_return;
  }

  base::rpc::Handled openWindow(OpenWindowContext context) override {
    block::answerOpenWindow(window_, opened_, device_.blockCount, open_, context);
    co_return;
  }

  base::rpc::Handled closeWindow(CloseWindowContext context) override {
    block::answerCloseWindow(opened_, context);
    co_return;
  }

  base::rpc::Handled read(ReadContext context) override {
    auto buffer = context.params().getBuffer();
    co_await block::answerRead(context,
                               [this, buffer](uint64_t at, uint32_t count, uint64_t offset) {
                                 return transferOne(buffer, at, count, offset, false);
                               });
    co_return;
  }

  base::rpc::Handled write(WriteContext context) override {
    auto params = context.params();
    auto moved = co_await transferOne(params.getBuffer(), params.getBlock(), params.getCount(),
                                      params.getOffset(), true);
    if (moved.status != SystemCallError::kSuccess) {
      context.fail(moved.status);
      co_return;
    }
    context.results().setTransferred(moved.blocks);
    context.reply();
    co_return;
  }

  // Flushes the device's write-back cache, replying only once done.
  //
  // A device with no cache is answered as flushed without sending a command, since callers need the
  // guarantee that earlier writes are durable, which on such a device they already are. kNoCall is
  // only for a device that caches writes and cannot be told to flush, a guarantee nothing here can
  // provide.
  base::rpc::Handled flush(FlushContext context) override {
    while (device_.suspended) {
      co_await *device_.resumed;
    }

    if (!device_.online) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }

    if (!device_.flushCommand) {
      if (device_.volatileCache) {
        context.fail(SystemCallError::kNoCall);
      } else {
        context.reply();
      }

      co_return;
    }

    auto request = device_.port->commandRequest();
    request.setCommand(device_.flushCommand);
    request.setDevice(kDeviceLinear);
    request.setTimeoutMilliseconds(beginCommand(device_));

    auto response = co_await request.send();
    endCommand(device_);
    if (!response.ok()) {
      base::logError("%s failed a cache flush with %ld.", device_.name.c_str(),
                     static_cast<long>(response.status()));
      context.fail(response.status());
      co_return;
    }

    context.reply();
    co_return;
  }

  // One TRIM of up to a list's worth of entries, each as long as an entry can be, taken from the
  // ranges in order.
  base::rpc::Handled discard(DiscardContext context) override {
    if (!device_.trims || window_.readOnly()) {
      context.fail(SystemCallError::kNoCall);
      co_return;
    }

    while (device_.suspended) {
      co_await *device_.resumed;
    }

    if (!device_.online) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }

    std::vector<block::Range> ranges;
    if (auto status =
            block::placeDiscards(context.params().getRanges(), window_, device_.blockCount, ranges);
        status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }

    auto held = co_await device_.trimLock->lock();
    size_t used = 0;
    auto count =
        block::packDiscards(ranges, kTrimRanges, kTrimRangeSectors, kTrimRanges * kTrimRangeSectors,
                            [&](uint64_t first, uint64_t sectors) {
                              device_.trimList[used++] = first | (sectors << 48);
                            });
    for (auto entry = used; entry < kTrimRanges; ++entry) {
      device_.trimList[entry] = 0;
    }

    auto request = device_.port->commandRequest();
    request.setCommand(kCommandDataSetManagement);
    request.setFeatures(kDataSetTrim);
    request.setCount(kTrimListLength / 512);
    request.setDevice(kDeviceLinear);
    request.setBuffer(device_.trimBuffer);
    request.setLength(kTrimListLength);
    request.setWriting(true);
    request.setTimeoutMilliseconds(beginCommand(device_));

    auto response = co_await request.send();
    endCommand(device_);
    if (!response.ok()) {
      context.fail(device_.online ? response.status() : SystemCallError::kCanceled);
      co_return;
    }

    context.results().setDiscarded(count);
    context.reply();
    co_return;
  }

private:
  // One command's worth of a transfer, or less, between `count` blocks at `block` and the lent
  // buffer `buffer` at `offset`.
  base::Async<block::Moved> transferOne(uint32_t buffer, uint64_t block, uint32_t count,
                                        uint64_t offset, bool writing) {

    if (!count) {
      co_return block::Moved{SystemCallError::kInvalid, 0};
    }

    // The controller checks the range against the buffer; whose buffer it is, only this knows.
    if (std::none_of(lent_.begin(), lent_.end(),
                     [buffer](const Lent &lent) { return lent.id == buffer; })) {
      co_return block::Moved{SystemCallError::kNotFound, 0};
    }

    while (device_.suspended) {
      co_await *device_.resumed;
    }

    if (!device_.online) {
      co_return block::Moved{SystemCallError::kCanceled, 0};
    }

    if (auto status = window_.place(block, count, device_.blockCount, writing, block);
        status != SystemCallError::kSuccess) {
      co_return block::Moved{status, 0};
    }

    // At most one command's worth, which is what the controller can hold. A caller wanting more
    // asks again, using the returned byte count.
    count = std::min(count, device_.maximumTransfer / device_.blockSize);
    if (!device_.largeAddress) {
      count = std::min(count, kSmallSectorLimit);
    }

    auto length = static_cast<uint64_t>(count) * device_.blockSize;
    if (offset > std::numeric_limits<uint64_t>::max() - length) {
      co_return block::Moved{SystemCallError::kOutOfBounds, 0};
    }

    auto request = device_.port->commandRequest();
    if (device_.largeAddress) {
      request.setCommand(writing ? kCommandWriteDmaExtended : kCommandReadDmaExtended);
      request.setDevice(kDeviceLinear);
      request.setCount(static_cast<uint16_t>(count));
    } else {
      request.setCommand(writing ? kCommandWriteDma : kCommandReadDma);
      request.setDevice(static_cast<uint8_t>(kDeviceLinear | ((block >> 24) & 0xf)));

      // A 28-bit command's count is one byte, in which 256 sectors is written as zero.
      request.setCount(static_cast<uint16_t>(count & 0xff));
    }

    request.setLba(block);
    request.setLength(static_cast<uint32_t>(length));
    request.setOffset(offset);
    request.setWriting(writing);
    request.setTimeoutMilliseconds(beginCommand(device_));
    request.setBuffer(buffer);

    auto response = co_await request.send();
    endCommand(device_);

    // No separate diagnostic for a device error: the controller already logged the task file
    // registers, which is more than this side can see.
    if (!response.ok()) {
      co_return block::Moved{device_.online ? response.status() : SystemCallError::kCanceled, 0};
    }

    // A device that stopped early moved whole sectors or nothing reportable: a partial sector is
    // not a block the caller can be told about.
    auto transferred = response.results().getTransferred() / device_.blockSize;
    co_return block::Moved{SystemCallError::kSuccess, static_cast<uint32_t>(transferred)};
  }

  struct Lent {
    uint32_t id;
    uint64_t size;
  };

  base::Executor &executor() const { return *device_.executor; }

  BoundDevice &device_;
  block::Opener open_;
  block::Window window_;
  block::Windows opened_;

  // The controller's buffers this caller holds, and what they count against Block's limits,
  // including allocations still awaiting the controller.
  std::vector<Lent> lent_;
  size_t counted_ = 0;
  uint64_t bytes_ = 0;
  bool ended_ = false;
};

// One caller's connection. The server is declared after the service it answers through, so it is
// destroyed first.
struct Caller {
  Caller(BoundDevice &device, block::Opener open, block::Window window)
      : service(device, std::move(open), std::move(window)) {}

  BlockService service;
  std::unique_ptr<rpc::Block::Server> server;
};

class DeviceServer : public rpc::DeviceProvider::Service {
public:
  DeviceServer(base::Executor &executor, BoundDevice &device)
      : executor_(executor), device_(device) {}

  base::rpc::Handled connect(ConnectContext context) override {
    if (!device_.online) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }

    serve(context.paramHandles.client.take(), {});
    context.reply();
    co_return;
  }

  // Serves a caller, the Device Manager's or a window's.
  void serve(base::Channel client, block::Window window) {
    // Callers that have gone, with no call still being answered.
    std::erase_if(callers_, [](const auto &caller) {
      return caller->server->finished() && caller->server->idle();
    });

    auto caller = std::make_unique<Caller>(
        device_,
        [this](base::Channel opened, block::Window part) {
          serve(std::move(opened), std::move(part));
        },
        std::move(window));
    caller->server =
        std::make_unique<rpc::Block::Server>(executor_, std::move(client), caller->service);
    caller->server->onEnded(&BlockService::ended, &caller->service);
    caller->server->start();
    callers_.push_back(std::move(caller));
  }

  // Replies once the disk is flushed and in standby. See prepare().
  base::rpc::Handled prepareToStop(PrepareToStopContext context) override {
    device_.stoppingUntil = now() + kStoppingWindow;
    (void)co_await prepare(device_, !device_.stoppingAnnounced);
    device_.stoppingAnnounced = true;
    context.reply();
    co_return;
  }

  // Holds new commands, waits out the outstanding ones, and flushes the cache and spins the disk
  // down, as for the machine stopping, since the power goes either way. The first command after
  // waking is given a spun-down disk's time to answer.
  base::rpc::Handled suspend(SuspendContext context) override {
    device_.suspended = true;
    while (device_.outstanding) {
      co_await *device_.idle;
    }

    (void)co_await prepare(device_, false);
    context.reply();
    co_return;
  }

  // The disk lost power with its cache flushed and needs nothing to start again: its next command
  // spins it up. The controller was resumed before this.
  base::rpc::Handled resume(ResumeContext context) override {
    device_.suspended = false;
    device_.resumed->notify();
    context.reply();
    co_return;
  }

  base::rpc::Handled detach(DetachContext context) override {
    device_.online = false;
    if (device_.portTransport) {
      device_.portTransport->stop();
    }

    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  BoundDevice &device_;
  std::vector<std::unique_ptr<Caller>> callers_;
};

class AtaDisk : public rpc::DriverProvider::Service {
public:
  explicit AtaDisk(base::Executor &executor) : executor_(executor) {}

  base::rpc::Handled bind(BindContext context) override {
    auto description = context.params().getDevice();
    auto device = std::make_unique<BoundDevice>();
    device->name = description.getName().cStr();
    device->executor = &executor_;
    device->resumed = std::make_unique<base::Waiters>(executor_);
    device->idle = std::make_unique<base::Waiters>(executor_);
    auto portChannel = context.paramHandles.transport.take();

    if (!portChannel.valid()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    device->portTransport = std::make_unique<base::rpc::Client>(executor_, std::move(portChannel),
                                                                rpc::AtaPort::kInterfaceId);
    device->port = std::make_unique<rpc::AtaPort::Client>(*device->portTransport);
    device->portTransport->start();

    auto described = co_await device->port->infoRequest().send();
    if (!described.ok()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    // The packet command set needs a different driver regardless of bus. Declining lets the manager
    // offer the port to one, if one exists.
    if (described.results().getPacket()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    device->maximumTransfer = described.results().getMaximumTransfer();
    if (!device->maximumTransfer) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    if (!(co_await identify(*device))) {
      device->portTransport->stop();
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    if (device->trims && !co_await lendTrimList(*device)) {
      device->trims = false;
    }

    auto pair = base::Channel::create();
    servers_.push_back(std::make_unique<DeviceServer>(executor_, *device));
    device->providerServer = std::make_unique<rpc::DeviceProvider::Server>(
        executor_, std::move(pair.first), *servers_.back());
    device->providerServer->start();

    base::logInfo("Took %s: \"%s\", %llu blocks of %u bytes, %s addressing%s%s.",
                  device->name.c_str(), device->model.c_str(),
                  static_cast<unsigned long long>(device->blockCount), device->blockSize,
                  device->largeAddress ? "48-bit" : "28-bit",
                  device->flushCommand    ? ""
                  : device->volatileCache ? ", no cache flush"
                                          : ", nothing to flush",
                  device->trims ? ", trims" : "");

    context.handles.provider = std::move(pair.second);
    devices_.push_back(std::move(device));
    context.reply();
    co_return;
  }

private:
  // The buffer TRIM's list of ranges goes through, kept for as long as the device is. False if the
  // controller would not lend one, which leaves the device without discard rather than unbound.
  base::Async<bool> lendTrimList(BoundDevice &device) {
    auto allocation = device.port->allocateRequest();
    allocation.setSize(kTrimListLength);
    auto allocated = co_await allocation.send();
    if (!allocated.ok()) {
      base::logWarning("Could not allocate a TRIM buffer for %s: %ld.", device.name.c_str(),
                       static_cast<long>(allocated.status()));
      co_return false;
    }

    device.trimBuffer = allocated.results().getBuffer();
    device.trimPages = allocated.handles.pages.take();
    try {
      device.trimMapping = base::Vmar::reserve(kCurrentAddressSpace, kPageSize);
      device.trimList = reinterpret_cast<uint64_t *>(
          device.trimMapping.map(device.trimPages, kPageSize, MemoryPermissions::kReadWrite,
                                 MemoryCache::kWriteBack, 0, device.trimMapping.start()));
    } catch (const std::exception &thrown) {
      base::logWarning("Could not map %s's TRIM buffer: %s.", device.name.c_str(), thrown.what());
      co_return false;
    }

    device.trimLock = std::make_unique<base::AsyncMutex>(executor_);
    co_return true;
  }

  // Identifies the device and reads everything this driver needs from the response.
  base::Async<bool> identify(BoundDevice &device) {
    // Read through a buffer the controller lends, as a caller's transfers are, and copied out so it
    // can be returned before the answer is examined.
    auto allocation = device.port->allocateRequest();
    allocation.setSize(kIdentifyLength);
    auto allocated = co_await allocation.send();
    if (!allocated.ok()) {
      base::logError("Could not allocate an IDENTIFY buffer for %s: %ld.", device.name.c_str(),
                     static_cast<long>(allocated.status()));
      co_return false;
    }

    auto buffer = allocated.results().getBuffer();
    base::Pageset pages = allocated.handles.pages.take();

    auto request = device.port->commandRequest();
    request.setCommand(kCommandIdentify);
    request.setLength(kIdentifyLength);
    request.setBuffer(buffer);

    auto response = co_await request.send();

    uint8_t identify[kIdentifyLength] = {};
    auto read = response.ok() && (response.results().getTransferred() >= kIdentifyLength);
    if (read) {
      try {
        auto mapping = base::Vmar::reserve(kCurrentAddressSpace, kIdentifyLength);
        memcpy(identify,
               reinterpret_cast<const void *>(
                   mapping.map(pages, kIdentifyLength, MemoryPermissions::kRead,
                               MemoryCache::kWriteBack, 0, mapping.start())),
               kIdentifyLength);
      } catch (const std::exception &thrown) {
        base::logError("Could not map %s's IDENTIFY buffer: %s.", device.name.c_str(),
                       thrown.what());
        read = false;
      }
    }

    auto release = device.port->releaseRequest();
    release.setBuffer(buffer);
    (void)co_await release.send();

    if (!read) {
      base::logWarning("Declining %s: IDENTIFY failed (%ld).", device.name.c_str(),
                       static_cast<long>(response.status()));
      co_return false;
    }

    if (word(identify, kIdentifyConfiguration) & kConfigurationNotAta) {
      base::logWarning("Declining %s: it does not implement the register command set.",
                       device.name.c_str());
      co_return false;
    }

    // Linear addressing, which every modern device supports and nothing here provides an
    // alternative to. A device without it would need cylinder/head/sector arithmetic from words
    // this driver does not read.
    if (!(word(identify, kIdentifyCapabilities) & kCapabilityLinear)) {
      base::logWarning("Declining %s: it does not address blocks linearly.", device.name.c_str());
      co_return false;
    }

    device.model = text(identify, kIdentifyModel, kIdentifyModelWords);

    auto supported2 = word(identify, kIdentifyCommandsSupported2);
    auto enabled2 = word(identify, kIdentifyCommandsEnabled2);
    device.largeAddress =
        (supported2 & kSupportsLargeAddress) && (enabled2 & kSupportsLargeAddress);

    uint64_t blocks = 0;
    if (device.largeAddress) {
      for (size_t at = 0; at < 4; ++at) {
        blocks |= uint64_t{word(identify, kIdentifyLargeSectors + at)} << (16 * at);
      }
    }

    // The 28-bit count is what a device without 48-bit addressing reports, and also a saturated
    // value on a large device. Either way it is used only when the 48-bit words give nothing.
    if (!blocks) {
      blocks = uint64_t{word(identify, kIdentifySmallSectors)} |
               (uint64_t{word(identify, kIdentifySmallSectors + 1)} << 16);
      device.largeAddress = false;
    }

    if (!blocks) {
      base::logWarning("Declining %s: it reports no capacity.", device.name.c_str());
      co_return false;
    }

    if (!device.largeAddress && (blocks > kSmallAddressLimit)) {
      blocks = kSmallAddressLimit;
    }

    device.blockCount = blocks;
    device.blockSize = 512;

    auto sectorSize = word(identify, kIdentifySectorSize);
    if (((sectorSize & kSectorSizeValidMask) == kSectorSizeValid) &&
        (sectorSize & kSectorSizeLarge)) {
      auto words = uint32_t{word(identify, kIdentifySectorWords)} |
                   (uint32_t{word(identify, kIdentifySectorWords + 1)} << 16);
      if (words && (words <= device.maximumTransfer / 2)) {
        device.blockSize = words * 2;
      }
    }

    if (device.maximumTransfer < device.blockSize) {
      base::logWarning("Declining %s: its block size exceeds the transfer buffer.",
                       device.name.c_str());
      co_return false;
    }

    device.trims =
        device.largeAddress && (word(identify, kIdentifyDataSetManagement) & kSupportsTrim);
    device.volatileCache = (word(identify, kIdentifyCommandsEnabled1) & kSupportsWriteCache) != 0;
    device.standbySupported =
        (word(identify, kIdentifyCommandsSupported1) & kSupportsPowerManagement) != 0;
    if (supported2 & kSupportsFlushExtended) {
      device.flushCommand = kCommandFlushCacheExtended;
    } else if (supported2 & kSupportsFlush) {
      device.flushCommand = kCommandFlushCache;
    } else if (device.volatileCache) {
      // No flush command but a write cache enabled: the one case where a file system cannot get the
      // ordering guarantee its commit relies on. Reported once here rather than at each refused
      // flush.
      base::logWarning("%s has a write cache but no flush command; writes may not be durable.",
                       device.name.c_str());
    }

    co_return true;
  }

  base::Executor &executor_;
  std::vector<std::unique_ptr<BoundDevice>> devices_;
  std::vector<std::unique_ptr<DeviceServer>> servers_;
};

// Called by the Loader when the Device Manager opens the name this process declares.
class ProviderImplementation : public rpc::Provider::Service {
public:
  ProviderImplementation(base::Executor &executor, AtaDisk &driver)
      : executor_(executor), driver_(driver) {}

  base::rpc::Handled connect(ConnectContext context) override {
    auto server = std::make_unique<rpc::DriverProvider::Server>(
        executor_, context.paramHandles.client.take(), driver_);
    server->start();
    callers_.push_back(std::move(server));
    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  AtaDisk &driver_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace desktop::ata_disk

int main(int, char *[], char *[]) {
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

  desktop::ata_disk::AtaDisk driver(executor);
  desktop::ata_disk::ProviderImplementation answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
  server.start();

  executor.run();

  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}

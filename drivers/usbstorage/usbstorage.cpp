/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   USB mass-storage driver
 *   Desktop Drivers
 **********************************************************/
#include "../block/buffers.h"
#include "../block/model.h"
#include "../block/transfers.h"
#include "../block/window.h"

#include <algorithm>
#include <array>
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/timer.h>
#include <base/vmar.h>
#include <block.capnp.h>
#include <block.rpc.h>
#include <coroutine>
#include <cstdint>
#include <cstring>
#include <device.capnp.h>
#include <device.rpc.h>
#include <limits>
#include <memory>
#include <optional>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <usb.capnp.h>
#include <usb.rpc.h>
#include <utility>
#include <vector>

namespace desktop::usb_storage {
namespace {
constexpr size_t kPageSize = 0x1000;
constexpr size_t kTransferSize = 64 * 1024;
constexpr size_t kPayloadOffset = kPageSize;
constexpr size_t kBufferExtent = kPayloadOffset + kTransferSize;

constexpr uint32_t kCbwSignature = 0x43425355;
constexpr uint32_t kCswSignature = 0x53425355;

constexpr uint8_t kScsiTestUnitReady = 0x00;
constexpr uint8_t kScsiRequestSense = 0x03;
constexpr uint8_t kScsiInquiry = 0x12;
constexpr uint8_t kScsiModeSense6 = 0x1a;
constexpr uint8_t kScsiReadCapacity10 = 0x25;
constexpr uint8_t kScsiRead10 = 0x28;
constexpr uint8_t kScsiWrite10 = 0x2a;
constexpr uint8_t kScsiSynchronizeCache10 = 0x35;
constexpr uint8_t kScsiRead16 = 0x88;
constexpr uint8_t kScsiWrite16 = 0x8a;
constexpr uint8_t kScsiReadCapacity16 = 0x9e;

uint32_t readBe32(const uint8_t *bytes) {
  return (uint32_t{bytes[0]} << 24) | (uint32_t{bytes[1]} << 16) | (uint32_t{bytes[2]} << 8) |
         bytes[3];
}

uint64_t readBe64(const uint8_t *bytes) {
  return (uint64_t{readBe32(bytes)} << 32) | readBe32(bytes + 4);
}

void writeBe16(uint8_t *bytes, uint16_t value) {
  bytes[0] = static_cast<uint8_t>(value >> 8);
  bytes[1] = static_cast<uint8_t>(value);
}

void writeBe32(uint8_t *bytes, uint32_t value) {
  bytes[0] = static_cast<uint8_t>(value >> 24);
  bytes[1] = static_cast<uint8_t>(value >> 16);
  bytes[2] = static_cast<uint8_t>(value >> 8);
  bytes[3] = static_cast<uint8_t>(value);
}

void writeBe64(uint8_t *bytes, uint64_t value) {
  writeBe32(bytes, static_cast<uint32_t>(value >> 32));
  writeBe32(bytes + 4, static_cast<uint32_t>(value));
}

struct CommandBlockWrapper {
  uint32_t signature;
  uint32_t tag;
  uint32_t transferLength;
  uint8_t flags;
  uint8_t lun;
  uint8_t commandLength;
  uint8_t command[16];
} __attribute__((packed));

struct CommandStatusWrapper {
  uint32_t signature;
  uint32_t tag;
  uint32_t residue;
  uint8_t status;
} __attribute__((packed));

static_assert(sizeof(CommandBlockWrapper) == 31);
static_assert(sizeof(CommandStatusWrapper) == 13);

enum class CommandOutcome {
  good,
  checkCondition,
  failed,
  canceled,
};

struct CommandResult {
  CommandOutcome outcome = CommandOutcome::failed;
  uint32_t transferred = 0;
};

struct IoResult {
  SystemCallError status = SystemCallError::kUnexpected;
  uint32_t transferred = 0;
  bool ok() const { return status == SystemCallError::kSuccess; }
};
} // namespace

struct BoundDevice {
  explicit BoundDevice(base::Executor &executor) : commandLock(executor) {}

  std::string name;

  // What the device's INQUIRY data calls it: its vendor and product.
  std::string model;
  bool online = true;
  uint8_t interfaceNumber = 0;
  uint8_t bulkIn = 0;
  uint8_t bulkOut = 0;
  uint8_t maxLun = 0;
  uint32_t nextTag = 1;
  uint32_t blockSize = 0;
  uint64_t blockCount = 0;
  bool readOnly = false;

  std::unique_ptr<base::rpc::Client> usbTransport;
  std::unique_ptr<rpc::UsbDevice::Client> usb;

  base::Pageset buffer;
  base::Vmar bufferMapping;
  uint8_t *memory = nullptr;
  base::AsyncMutex commandLock;

  std::unique_ptr<rpc::DeviceProvider::Server> providerServer;
};

class StorageTransport {
public:
  StorageTransport(base::Executor &executor, BoundDevice &device)
      : executor_(executor), device_(device) {}

  base::Async<IoResult> transfer(uint8_t endpoint, size_t offset, size_t length) {
    if (!device_.online) {
      co_return IoResult{SystemCallError::kCanceled, 0};
    }
    auto request = device_.usb->transferRequest();
    request.setEndpoint(endpoint);
    request.setOffset(offset);
    request.setLength(static_cast<uint32_t>(length));
    request.handles.buffer = device_.buffer.duplicate();
    auto response = co_await request.send();
    if (!response.ok()) {
      auto status = response.status();
      if (!device_.online || (status == SystemCallError::kNotFound)) {
        status = SystemCallError::kCanceled;
      }
      co_return IoResult{status, 0};
    }
    co_return IoResult{SystemCallError::kSuccess, response.results().getTransferred()};
  }

  base::Async<IoResult> control(uint8_t requestType, uint8_t requestNumber, uint16_t value,
                                uint16_t index, size_t offset, size_t length) {
    if (!device_.online) {
      co_return IoResult{SystemCallError::kCanceled, 0};
    }
    auto request = device_.usb->controlRequest();
    request.setRequestType(requestType);
    request.setRequest(requestNumber);
    request.setValue(value);
    request.setIndex(index);
    request.setOffset(offset);
    request.setLength(static_cast<uint32_t>(length));
    if (length) {
      request.handles.buffer = device_.buffer.duplicate();
    }
    auto response = co_await request.send();
    if (!response.ok()) {
      auto status = response.status();
      if (!device_.online || (status == SystemCallError::kNotFound)) {
        status = SystemCallError::kCanceled;
      }
      co_return IoResult{status, 0};
    }
    co_return IoResult{SystemCallError::kSuccess, response.results().getTransferred()};
  }

  base::Async<bool> clearHalt(uint8_t endpoint) {
    if (!device_.online) {
      co_return false;
    }
    auto request = device_.usb->clearHaltRequest();
    request.setEndpoint(endpoint);
    auto response = co_await request.send();
    co_return response.ok();
  }

  base::Async<bool> resetRecovery() {
    auto reset = co_await control(0x21, 0xff, 0, device_.interfaceNumber, 0, 0);
    auto input = co_await clearHalt(device_.bulkIn);
    auto output = co_await clearHalt(device_.bulkOut);
    co_return reset.ok() && input &&output;
  }

  base::Async<CommandResult> command(const uint8_t *cdb, size_t cdbLength, uint32_t transferLength,
                                     bool input) {
    if (!device_.online) {
      co_return CommandResult{CommandOutcome::canceled, 0};
    }
    if (!cdbLength || (cdbLength > 16) || (transferLength > kTransferSize)) {
      co_return CommandResult{};
    }

    auto tag = device_.nextTag++;
    if (!device_.nextTag) {
      device_.nextTag = 1;
    }
    auto *cbw = reinterpret_cast<CommandBlockWrapper *>(device_.memory);
    memset(cbw, 0, sizeof(*cbw));
    cbw->signature = kCbwSignature;
    cbw->tag = tag;
    cbw->transferLength = transferLength;
    cbw->flags = input ? 0x80 : 0;
    cbw->lun = 0;
    cbw->commandLength = static_cast<uint8_t>(cdbLength);
    memcpy(cbw->command, cdb, cdbLength);

    auto sent = co_await transfer(device_.bulkOut, 0, sizeof(*cbw));
    if (!sent.ok() || (sent.transferred != sizeof(*cbw))) {
      if (sent.status == SystemCallError::kCanceled) {
        co_return CommandResult{CommandOutcome::canceled, 0};
      }
      (void)co_await resetRecovery();
      co_return CommandResult{};
    }

    uint32_t dataTransferred = 0;
    bool dataStalled = false;
    if (transferLength) {
      auto data = co_await transfer(input ? device_.bulkIn : device_.bulkOut, kPayloadOffset,
                                    transferLength);
      if (!data.ok()) {
        if (data.status == SystemCallError::kCanceled) {
          co_return CommandResult{CommandOutcome::canceled, 0};
        }
        if (data.status != SystemCallError::kNotReady) {
          (void)co_await resetRecovery();
          co_return CommandResult{};
        }
        dataStalled = true;
        if (!(co_await clearHalt(input ? device_.bulkIn : device_.bulkOut))) {
          (void)co_await resetRecovery();
          co_return CommandResult{};
        }
      } else {
        dataTransferred = data.transferred;
      }
    }

    auto status = co_await transfer(device_.bulkIn, 0, sizeof(CommandStatusWrapper));
    if (!status.ok() && (status.status == SystemCallError::kNotReady)) {
      if (!(co_await clearHalt(device_.bulkIn))) {
        (void)co_await resetRecovery();
        co_return CommandResult{};
      }
      status = co_await transfer(device_.bulkIn, 0, sizeof(CommandStatusWrapper));
    }
    if (!status.ok() || (status.transferred != sizeof(CommandStatusWrapper))) {
      if (status.status == SystemCallError::kCanceled) {
        co_return CommandResult{CommandOutcome::canceled, 0};
      }
      (void)co_await resetRecovery();
      co_return CommandResult{};
    }

    auto *csw = reinterpret_cast<const CommandStatusWrapper *>(device_.memory);
    if ((csw->signature != kCswSignature) || (csw->tag != tag) || (csw->residue > transferLength) ||
        (csw->status > 2)) {
      (void)co_await resetRecovery();
      co_return CommandResult{};
    }

    auto transferred = transferLength - csw->residue;
    if ((!dataStalled && (dataTransferred < transferred)) ||
        (!input && !dataStalled && (dataTransferred != transferLength))) {
      (void)co_await resetRecovery();
      co_return CommandResult{};
    }
    if (csw->status == 2) {
      (void)co_await resetRecovery();
      co_return CommandResult{};
    }
    if (dataStalled && !csw->status) {
      (void)co_await resetRecovery();
      co_return CommandResult{};
    }
    co_return CommandResult{csw->status ? CommandOutcome::checkCondition : CommandOutcome::good,
                            transferred};
  }

  base::Async<bool> delay(uint64_t microseconds) {
    auto timer = base::Timer::create();
    timer.setAfter(std::chrono::microseconds(microseconds));
    auto status = co_await base::Awaitable(executor_, timer.handle());
    co_return status == SystemCallError::kSuccess;
  }

private:
  base::Executor &executor_;
  BoundDevice &device_;
};

struct Sense {
  bool valid = false;
  uint8_t key = 0;
  uint8_t asc = 0;
  uint8_t ascq = 0;
};

base::Async<Sense> requestSense(StorageTransport &transport, BoundDevice &device) {
  uint8_t command[6] = {kScsiRequestSense, 0, 0, 0, 18, 0};
  auto result = co_await transport.command(command, sizeof(command), 18, true);
  Sense sense;
  if ((result.outcome == CommandOutcome::good) && (result.transferred >= 14)) {
    auto data = device.memory + kPayloadOffset;
    sense.valid = true;
    sense.key = data[2] & 0xf;
    sense.asc = data[12];
    sense.ascq = data[13];
  }
  co_return sense;
}

// Waits for the medium to report ready, as a device just powered or reset reports a unit attention
// first. False if it never did, or the device went away.
base::Async<bool> waitUntilReady(StorageTransport &transport, BoundDevice &device) {
  uint8_t ready[6] = {kScsiTestUnitReady, 0, 0, 0, 0, 0};
  for (unsigned attempt = 0; attempt < 20; ++attempt) {
    auto tested = co_await transport.command(ready, sizeof(ready), 0, false);
    if (tested.outcome == CommandOutcome::good) {
      co_return true;
    }
    if (tested.outcome == CommandOutcome::canceled) {
      co_return false;
    }
    (void)co_await requestSense(transport, device);
    (void)co_await transport.delay(100000);
  }
  co_return false;
}

base::Async<bool> start(StorageTransport &transport, BoundDevice &device) {
  auto maximumLun = co_await transport.control(0xa1, 0xfe, 0, device.interfaceNumber, 0, 1);
  if (maximumLun.ok()) {
    if (maximumLun.transferred != 1) {
      co_return false;
    }
    device.maxLun = device.memory[0];
  } else if (maximumLun.status != SystemCallError::kNotReady) {
    co_return false;
  }

  uint8_t inquiry[6] = {kScsiInquiry, 0, 0, 0, 36, 0};
  auto inquired = co_await transport.command(inquiry, sizeof(inquiry), 36, true);
  if ((inquired.outcome != CommandOutcome::good) || (inquired.transferred < 36) ||
      ((device.memory[kPayloadOffset] & 0x1f) != 0)) {
    co_return false;
  }
  auto vendor = block::modelText(device.memory + kPayloadOffset + 8, 8);
  auto product = block::modelText(device.memory + kPayloadOffset + 16, 16);
  device.model = (vendor.empty() || product.empty()) ? vendor + product : vendor + " " + product;

  if (!co_await waitUntilReady(transport, device)) {
    co_return false;
  }

  uint8_t capacity10[10] = {kScsiReadCapacity10};
  auto capacity = co_await transport.command(capacity10, sizeof(capacity10), 8, true);
  if ((capacity.outcome != CommandOutcome::good) || (capacity.transferred < 8)) {
    co_return false;
  }
  auto lastBlock = uint64_t{readBe32(device.memory + kPayloadOffset)};
  auto blockSize = readBe32(device.memory + kPayloadOffset + 4);
  if (lastBlock == std::numeric_limits<uint32_t>::max()) {
    uint8_t capacity16[16] = {kScsiReadCapacity16, 0x10};
    capacity16[13] = 32;
    capacity = co_await transport.command(capacity16, sizeof(capacity16), 32, true);
    if ((capacity.outcome != CommandOutcome::good) || (capacity.transferred < 12)) {
      co_return false;
    }
    lastBlock = readBe64(device.memory + kPayloadOffset);
    blockSize = readBe32(device.memory + kPayloadOffset + 8);
  }
  if (!blockSize || (blockSize > kTransferSize) ||
      (lastBlock == std::numeric_limits<uint64_t>::max())) {
    co_return false;
  }
  device.blockSize = blockSize;
  device.blockCount = lastBlock + 1;

  uint8_t mode[6] = {kScsiModeSense6, 0x08, 0x3f, 0, 192, 0};
  auto sensed = co_await transport.command(mode, sizeof(mode), 192, true);
  if ((sensed.outcome == CommandOutcome::good) && (sensed.transferred >= 4)) {
    device.readOnly = (device.memory[kPayloadOffset + 2] & 0x80) != 0;
  }
  co_return true;
}

SystemCallError commandError(CommandOutcome outcome) {
  return outcome == CommandOutcome::canceled ? SystemCallError::kCanceled
                                             : SystemCallError::kUnexpected;
}

class BlockService : public rpc::Block::Service {
public:
  BlockService(base::Executor &executor, BoundDevice &device, block::Opener open,
               block::Window window)
      : device_(device), transport_(executor, device), open_(std::move(open)),
        window_(std::move(window)) {}

  base::rpc::Handled info(InfoContext context) override {
    if (!device_.online || (window_.usable() != SystemCallError::kSuccess)) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    context.results().setBlockSize(device_.blockSize);
    context.results().setBlockCount(window_.blocks(device_.blockCount));
    context.results().setReadOnly(device_.readOnly || window_.readOnly());
    context.results().setMedium(::Medium::USB);
    context.results().setModel(device_.model.c_str());
    context.results().setMaximumTransfer(static_cast<uint32_t>(kTransferSize));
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

  base::rpc::Handled allocate(AllocateContext context) override {
    block::answerAllocate(buffers_, context);
    co_return;
  }

  base::rpc::Handled release(ReleaseContext context) override {
    block::answerRelease(buffers_, context);
    co_return;
  }

  // The caller went: its buffers go with it, though a transfer still running holds its own until
  // done, and the windows it opened close.
  static void ended(void *state) {
    auto &service = *static_cast<BlockService *>(state);
    service.buffers_.clear();
    service.opened_.closeAll();
    service.window_.ended();
  }

  // SCSI has UNMAP, which this driver does not send: few bridges between USB and a drive support
  // it, and a stick that did would have to be asked which limits it has first.
  base::rpc::Handled discard(DiscardContext context) override {
    context.fail(SystemCallError::kNoCall);
    co_return;
  }

  base::rpc::Handled flush(FlushContext context) override {
    auto held = co_await device_.commandLock.lock();
    if (!device_.online) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    uint8_t command[10] = {kScsiSynchronizeCache10};
    auto result = co_await transport_.command(command, sizeof(command), 0, false);
    if (result.outcome == CommandOutcome::checkCondition) {
      auto sense = co_await requestSense(transport_, device_);
      context.fail(sense.valid && (sense.key == 5) ? SystemCallError::kNoCall
                                                   : SystemCallError::kUnexpected);
      co_return;
    }
    if (result.outcome != CommandOutcome::good) {
      context.fail(commandError(result.outcome));
      co_return;
    }
    context.reply();
    co_return;
  }

private:
  // One command's worth of a transfer, or less, between `count` blocks at `block` and the lent
  // buffer `bufferId` at `offset`.
  base::Async<block::Moved> transferOne(uint32_t bufferId, uint64_t block, uint32_t count,
                                        uint64_t offset, bool writing) {

    if (!count) {
      co_return block::Moved{SystemCallError::kInvalid, 0};
    }
    if (!device_.online) {
      co_return block::Moved{SystemCallError::kCanceled, 0};
    }
    if (writing && device_.readOnly) {
      co_return block::Moved{SystemCallError::kAccessDenied, 0};
    }
    if (auto status = window_.place(block, count, device_.blockCount, writing, block);
        status != SystemCallError::kSuccess) {
      co_return block::Moved{status, 0};
    }
    auto maximum = static_cast<uint32_t>(kTransferSize / device_.blockSize);
    count = std::min(count, maximum);
    auto length = static_cast<size_t>(count) * device_.blockSize;

    std::shared_ptr<block::Buffer> buffer;
    if (auto found = buffers_.find(bufferId, offset, length, buffer);
        found != SystemCallError::kSuccess) {
      co_return block::Moved{found, 0};
    }

    auto held = co_await device_.commandLock.lock();
    if (!device_.online) {
      co_return block::Moved{SystemCallError::kCanceled, 0};
    }

    if (writing) {
      memcpy(device_.memory + kPayloadOffset, buffer->base() + offset, length);
    }

    uint8_t command[16] = {};
    size_t commandLength = 0;
    if ((block <= std::numeric_limits<uint32_t>::max()) &&
        (count <= std::numeric_limits<uint16_t>::max()) &&
        (count - 1 <= std::numeric_limits<uint32_t>::max() - block)) {
      command[0] = writing ? kScsiWrite10 : kScsiRead10;
      writeBe32(command + 2, static_cast<uint32_t>(block));
      writeBe16(command + 7, static_cast<uint16_t>(count));
      commandLength = 10;
    } else {
      command[0] = writing ? kScsiWrite16 : kScsiRead16;
      writeBe64(command + 2, block);
      writeBe32(command + 10, count);
      commandLength = 16;
    }

    auto result = co_await transport_.command(command, commandLength, static_cast<uint32_t>(length),
                                              !writing);
    if (result.outcome != CommandOutcome::good) {
      co_return block::Moved{commandError(result.outcome), 0};
    }
    if (result.transferred % device_.blockSize) {
      co_return block::Moved{SystemCallError::kUnexpected, 0};
    }
    auto transferred = result.transferred / device_.blockSize;
    if (!writing && transferred) {
      memcpy(buffer->base() + offset, device_.memory + kPayloadOffset,
             static_cast<size_t>(transferred) * device_.blockSize);
    }
    co_return block::Moved{SystemCallError::kSuccess, static_cast<uint32_t>(transferred)};
  }

  BoundDevice &device_;
  StorageTransport transport_;
  block::Opener open_;
  block::Window window_;
  block::Windows opened_;
  block::Buffers buffers_;
};

// One caller's connection. The server is declared after the service it answers through, so it is
// destroyed first.
struct Caller {
  Caller(base::Executor &executor, BoundDevice &device, block::Opener open, block::Window window)
      : service(executor, device, std::move(open), std::move(window)) {}

  BlockService service;
  std::unique_ptr<rpc::Block::Server> server;
};

class DeviceServer : public rpc::DeviceProvider::Service {
public:
  DeviceServer(base::Executor &executor, BoundDevice &device)
      : executor_(executor), device_(device), transport_(executor, device) {}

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
        executor_, device_,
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

  // Holds every command from now until resume, by taking the lock each one takes, which also waits
  // out the one under way; then writes the device's cache to the medium, since the power goes.
  base::rpc::Handled suspend(SuspendContext context) override {
    suspendHeld_.emplace(co_await device_.commandLock.lock());
    if (device_.online) {
      uint8_t command[10] = {kScsiSynchronizeCache10};
      auto result = co_await transport_.command(command, sizeof(command), 0, false);
      if (result.outcome == CommandOutcome::checkCondition) {
        (void)co_await requestSense(transport_, device_);
      }
    }
    context.reply();
    co_return;
  }

  // The controller addressed and configured the device again before this. A device that lost power
  // reports a unit attention before anything else, so it is asked until ready, then the held
  // commands go through.
  base::rpc::Handled resume(ResumeContext context) override {
    auto ready = !device_.online || co_await waitUntilReady(transport_, device_);
    if (!ready) {
      base::logError("%s was not ready after waking.", device_.name.c_str());
    }
    suspendHeld_.reset();
    if (!ready) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled detach(DetachContext context) override {
    device_.online = false;
    if (device_.usbTransport) {
      device_.usbTransport->stop();
    }
    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  BoundDevice &device_;
  StorageTransport transport_;
  std::optional<base::AsyncMutex::Guard> suspendHeld_;
  std::vector<std::unique_ptr<Caller>> callers_;
};

class UsbStorage : public rpc::DriverProvider::Service {
public:
  explicit UsbStorage(base::Executor &executor) : executor_(executor) {}

  base::rpc::Handled bind(BindContext context) override {
    auto description = context.params().getDevice();
    auto device = std::make_unique<BoundDevice>(executor_);
    device->name = description.getName().cStr();
    auto usbChannel = context.paramHandles.transport.take();
    if (!usbChannel.valid()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    device->usbTransport = std::make_unique<base::rpc::Client>(executor_, std::move(usbChannel),
                                                               rpc::UsbDevice::kInterfaceId);
    device->usb = std::make_unique<rpc::UsbDevice::Client>(*device->usbTransport);
    device->usbTransport->start();

    auto information = co_await device->usb->infoRequest().send();
    if (!information.ok()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    auto interface = information.results().getInterface();
    if ((interface.getInterfaceClass() != 8) || (interface.getInterfaceSubclass() != 6) ||
        (interface.getInterfaceProtocol() != 0x50)) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    device->interfaceNumber = interface.getInterfaceNumber();
    for (auto endpoint : interface.getEndpoints()) {
      if ((endpoint.getAttributes() & 3) != 2) {
        continue;
      }
      if (endpoint.getAddress() & 0x80) {
        if (device->bulkIn) {
          context.fail(SystemCallError::kNotFound);
          co_return;
        }
        device->bulkIn = endpoint.getAddress();
      } else {
        if (device->bulkOut) {
          context.fail(SystemCallError::kNotFound);
          co_return;
        }
        device->bulkOut = endpoint.getAddress();
      }
    }
    if (!device->bulkIn || !device->bulkOut) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    try {
      device->buffer = base::PagesetRef::create(kBufferExtent);
      device->buffer.alloc(0, kBufferExtent);
      device->bufferMapping = base::Vmar::reserve(kCurrentAddressSpace, kBufferExtent);
      device->memory = reinterpret_cast<uint8_t *>(
          device->bufferMapping.map(device->buffer, kBufferExtent, MemoryPermissions::kReadWrite,
                                    MemoryCache::kWriteBack, 0, device->bufferMapping.start()));
    } catch (...) {
      context.fail(SystemCallError::kNoMemory);
      co_return;
    }

    StorageTransport transport(executor_, *device);
    if (!(co_await start(transport, *device))) {
      device->usbTransport->stop();
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto pair = base::Channel::create();
    servers_.push_back(std::make_unique<DeviceServer>(executor_, *device));
    device->providerServer = std::make_unique<rpc::DeviceProvider::Server>(
        executor_, std::move(pair.first), *servers_.back());
    device->providerServer->start();

    base::logInfo("Took %s: USB storage LUN 0, %llu blocks of %u bytes%s%s.", device->name.c_str(),
                  static_cast<unsigned long long>(device->blockCount), device->blockSize,
                  device->readOnly ? ", read only" : "",
                  device->maxLun ? ", additional LUNs deferred" : "");
    context.handles.provider = std::move(pair.second);
    devices_.push_back(std::move(device));
    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  std::vector<std::unique_ptr<BoundDevice>> devices_;
  std::vector<std::unique_ptr<DeviceServer>> servers_;
};

class ProviderImplementation : public rpc::Provider::Service {
public:
  ProviderImplementation(base::Executor &executor, UsbStorage &driver)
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
  UsbStorage &driver_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace desktop::usb_storage

int main(int, char *[], char *[]) {
  auto provider = desktop::base::providerChannel();
  if (!provider.isValid()) {
    return 1;
  }
  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }
  desktop::usb_storage::UsbStorage driver(executor);
  desktop::usb_storage::ProviderImplementation answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
  server.start();
  executor.run();
  return 1;
}

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   NVMe controller
 *   Desktop Drivers
 **********************************************************/
#include "../block/buffers.h"

#include <pci/pci.h>

#include <algorithm>
#include <array>
#include <atomic>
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
#include <base/system/time.h>
#include <base/timer.h>
#include <base/vmar.h>
#include <base/waiters.h>
#include <block.capnp.h>
#include <block.rpc.h>
#include <coroutine>
#include <cstring>
#include <deque>
#include <device.capnp.h>
#include <device.rpc.h>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <vector>

// A PCI Express NVMe controller, serving one namespace as Block. See drivers/README.md.
//
// Register and structure layouts are from the NVM Express Base Specification 2.0 and the NVM
// Command Set Specification 1.0; section numbers below refer to the base specification.
namespace desktop::nvme {
namespace {
constexpr size_t kPageSize = 0x1000;

// The pool the manifest requests, and its division. Every queue and the PRP lists are page aligned,
// which the controller requires of a queue's base (3.3.1) and which keeps a PRP list inside one
// page.
constexpr size_t kDmaPoolSize = 1024 * 1024;
constexpr size_t kAdminSubmissionOffset = 0x0000;
constexpr size_t kAdminCompletionOffset = 0x1000;
constexpr size_t kSubmissionOffset = 0x2000;
constexpr size_t kCompletionOffset = 0x3000;
constexpr size_t kIdentifyOffset = 0x4000;
constexpr size_t kPrpListOffset = 0x5000;
constexpr size_t kPayloadOffset = 0x8000;
static_assert((kAdminSubmissionOffset < kIdentifyOffset) &&
              (kAdminCompletionOffset < kIdentifyOffset) && (kSubmissionOffset < kIdentifyOffset) &&
              (kCompletionOffset < kIdentifyOffset) && (kIdentifyOffset < kPrpListOffset));
constexpr size_t kQueuePages = kPayloadOffset / kPageSize;

// Queue depths. The admin queue carries only the commands bind issues, one at a time. The I/O queue
// holds one entry per slot, and a queue of n entries holds at most n - 1 outstanding (3.3.1.5).
constexpr uint16_t kAdminQueueSize = 16;
constexpr uint16_t kQueueSize = 32;

// How many transfers may be outstanding and how much each moves, as in VirtioBlock: file system
// reads are page faults, which wait for a slot rather than being refused.
constexpr size_t kMaxSlots = 8;
constexpr size_t kSlotSize = 16 * kPageSize;
constexpr size_t kPrpListSize = (kSlotSize / kPageSize) * sizeof(uint64_t);
static_assert(kMaxSlots < kQueueSize);
static_assert(kMaxSlots * kPrpListSize <= kPayloadOffset - kPrpListOffset);
static_assert(kPageSize % kPrpListSize == 0);

constexpr size_t kSubmissionEntrySize = 64;
constexpr size_t kCompletionEntrySize = 16;
static_assert(kQueueSize * kSubmissionEntrySize <= kPageSize);
static_assert(kAdminQueueSize * kSubmissionEntrySize <= kPageSize);

// How long a command may take before the controller is considered unresponsive: the five seconds
// the AHCI and xHCI drivers allow.
constexpr uint64_t kCommandTimeout = 5ull * 1000 * 1000;

// How often a wait for the controller's ready bit looks again.
constexpr uint64_t kReadyPoll = 1000;

// Controller registers (3.1.4).
constexpr size_t kCapabilities = 0x00;
constexpr size_t kVersion = 0x08;
constexpr size_t kConfiguration = 0x14;
constexpr size_t kStatus = 0x1c;
constexpr size_t kAdminQueueAttributes = 0x24;
constexpr size_t kAdminSubmissionQueue = 0x28;
constexpr size_t kAdminCompletionQueue = 0x30;
constexpr size_t kDoorbells = 0x1000;

constexpr uint32_t kConfigurationEnable = 1u << 0;
constexpr uint32_t kConfigurationSubmissionEntry = 6u << 16;
constexpr uint32_t kConfigurationCompletionEntry = 4u << 20;
constexpr uint32_t kConfigurationShutdownMask = 3u << 14;
constexpr uint32_t kConfigurationShutdownNormal = 1u << 14;
constexpr uint32_t kStatusReady = 1u << 0;
constexpr uint32_t kStatusFatal = 1u << 1;
constexpr uint32_t kStatusShutdownMask = 3u << 2;
constexpr uint32_t kStatusShutdownComplete = 2u << 2;

// How long a shutdown notification may take: what the controller declares as its entry latency
// (RTD3E), but at least five seconds, since many declare nothing, and at most a minute, the bounds
// Linux uses.
constexpr uint64_t kShutdownMinimum = 5ull * 1000 * 1000;
constexpr uint64_t kShutdownMaximum = 60ull * 1000 * 1000;

// Programs are demand-paged from volumes until the machine stops, so a controller told it is
// stopping may be asked for more and brought back. For this long after being told, it is told again
// once it has been idle for kRenotifyDelay, so it is shut down when the power goes. A stop that has
// not happened by then has failed, and the controller is left running.
constexpr uint64_t kStoppingWindow = 30ull * 1000 * 1000;
constexpr uint64_t kRenotifyDelay = 50 * 1000;

constexpr uint64_t kCapabilityNvmCommandSet = uint64_t{1} << 37;

// Admin and NVM command opcodes.
constexpr uint8_t kCreateSubmissionQueue = 0x01;
constexpr uint8_t kCreateCompletionQueue = 0x05;
constexpr uint8_t kIdentify = 0x06;
constexpr uint8_t kSetFeatures = 0x09;
constexpr uint8_t kGetFeatures = 0x0a;
constexpr uint8_t kFlush = 0x00;
constexpr uint8_t kWrite = 0x01;
constexpr uint8_t kRead = 0x02;
constexpr uint8_t kDatasetManagement = 0x09;

constexpr uint32_t kIdentifyNamespace = 0x00;
constexpr uint32_t kIdentifyController = 0x01;
constexpr uint32_t kIdentifyActiveNamespaces = 0x02;
constexpr uint32_t kFeatureQueueCount = 0x07;
constexpr uint32_t kFeatureAutonomousPowerStates = 0x0c;

// The Identify Controller field listing the optional NVM commands (ONCS), and its bit for Dataset
// Management, which is how a controller is told blocks are no longer in use.
constexpr size_t kIdentifyOptionalCommands = 520;
constexpr uint16_t kOptionalDatasetManagement = 1u << 2;

// Dataset Management's Deallocate attribute (dword 11), and one range of the list it reads (figure
// 375): context attributes, a length in blocks and the first block.
constexpr uint32_t kDatasetDeallocate = 1u << 2;
struct DatasetRange {
  uint32_t attributes;
  uint32_t blocks;
  uint64_t first;
};
static_assert(sizeof(DatasetRange) == 16);

// The most one discard deallocates, in bytes. A range could name four billion blocks, but a
// controller may take time in proportion, and the watchdog allows each command five seconds.
constexpr uint64_t kDiscardMost = uint64_t{1} << 30;

// Identify Controller fields for power states: the number of states less one, whether autonomous
// transitions are supported, and the first of 32 descriptors (5.17.2.1, figure 276).
constexpr size_t kIdentifyPowerStates = 263;
constexpr size_t kIdentifyAutonomousSupport = 265;
constexpr size_t kIdentifyPowerStateDescriptors = 2048;
constexpr size_t kPowerStateDescriptorSize = 32;
constexpr size_t kPowerStateLimit = 32;
constexpr uint8_t kPowerStateNonOperational = 1u << 1;

// How autonomous transitions are chosen, as Linux's defaults choose them: a non-operational state
// whose entry and exit together take at most kQuickStateLatency is entered after kQuickIdle; one
// taking at most kSlowStateLatency after kSlowIdle. One of each at most, the deepest qualifying,
// and none whose exit alone exceeds kSlowStateLatency. Latencies in µs, idle times in ms.
constexpr uint32_t kQuickStateLatency = 15 * 1000;
constexpr uint32_t kSlowStateLatency = 100 * 1000;
constexpr uint32_t kQuickIdle = 100;
constexpr uint32_t kSlowIdle = 2000;

// The one I/O queue pair's identifier, and the interrupt vector its completions raise, which is the
// admin queue's too: the driver programs one message.
constexpr uint16_t kQueueId = 1;

uint32_t read32(const volatile uint8_t *base, size_t offset) {
  return *reinterpret_cast<const volatile uint32_t *>(base + offset);
}

// A 64-bit register as two halves, low first, which every controller must accept (3.1.4) and which
// works on buses that split wider accesses.
uint64_t read64(const volatile uint8_t *base, size_t offset) {
  uint64_t low = read32(base, offset);
  uint64_t high = read32(base, offset + 4);
  return low | (high << 32);
}

void write32(volatile uint8_t *base, size_t offset, uint32_t value) {
  *reinterpret_cast<volatile uint32_t *>(base + offset) = value;
}

void write64(volatile uint8_t *base, size_t offset, uint64_t value) {
  write32(base, offset, static_cast<uint32_t>(value));
  write32(base, offset + 4, static_cast<uint32_t>(value >> 32));
}

// A submission queue entry (4.2).
struct Command {
  uint32_t dword0;
  uint32_t namespaceId;
  uint64_t reserved;
  uint64_t metadata;
  uint64_t prp1;
  uint64_t prp2;
  uint32_t dword10;
  uint32_t dword11;
  uint32_t dword12;
  uint32_t dword13;
  uint32_t dword14;
  uint32_t dword15;
};
static_assert(sizeof(Command) == kSubmissionEntrySize);

// A completion queue entry (4.6). The phase bit is bit 0 of `status`; the status field is the rest.
struct Completion {
  uint32_t result;
  uint32_t reserved;
  uint16_t submissionHead;
  uint16_t submissionId;
  uint16_t commandId;
  uint16_t status;
};
static_assert(sizeof(Completion) == kCompletionEntrySize);

struct SubmissionQueue {
  uint8_t *entries = nullptr;
  uint64_t address = 0;
  uint16_t size = 0;
  uint16_t tail = 0;
  volatile uint32_t *doorbell = nullptr;
};

struct CompletionQueue {
  uint8_t *entries = nullptr;
  uint64_t address = 0;
  uint16_t size = 0;
  uint16_t head = 0;

  // What the phase bit of an entry the controller has written this pass reads as. The queue starts
  // zeroed, so the first pass writes ones, and each wrap inverts it (3.3.3.2.1).
  uint16_t phase = 1;
  volatile uint32_t *doorbell = nullptr;
};

// One command's progress, which the issuing coroutine waits on.
struct Pending {
  bool busy = false;
  bool issued = false;
  bool done = false;
  bool timedOut = false;

  // Set when the issuer gave up on a command the controller still owns. The slot's memory stays
  // reserved until the controller completes it, since the controller may still be writing there.
  bool abandoned = false;

  // When the watchdog gives up on it, in monotonic microseconds.
  uint64_t deadline = 0;
  uint16_t status = 0;
  uint32_t result = 0;
  std::coroutine_handle<> waiter;
};

class PendingAwaiter {
public:
  PendingAwaiter(Pending &pending, const bool &stopped) : pending_(pending), stopped_(stopped) {}
  bool await_ready() const { return pending_.done || stopped_; }
  void await_suspend(std::coroutine_handle<> waiter) { pending_.waiter = waiter; }
  void await_resume() const {}

private:
  Pending &pending_;
  const bool &stopped_;
};

// One transfer's share of the pool: its data buffer and the PRP list describing it.
struct Slot {
  Pending pending;
  uint8_t *payload = nullptr;
  uint64_t payloadAddress = 0;
  uint64_t *prpList = nullptr;
  uint64_t prpListAddress = 0;
};

constexpr size_t kNoSlot = ~size_t{0};

uint64_t now() {
  uint64_t nanoseconds = 0;
  (void)base::clockGet(Clock::kMonotonic, &nanoseconds);
  return nanoseconds / 1000;
}

// The Autonomous Power State Transition feature's data: for each power state, the state to move to
// after the drive has been idle in it for a time (5.27.1.6). A zero entry never moves.
struct PowerStatePlan {
  std::array<uint64_t, kPowerStateLimit> table{};

  // The states chosen, for the log, such as "PS3 after 100 ms, PS4 after 2000 ms".
  std::string summary;
};

// Plans transitions from an Identify Controller structure, or returns false if the controller does
// not support them or has no state worth entering.
bool planPowerStates(const uint8_t *identify, PowerStatePlan &plan) {
  if (!(identify[kIdentifyAutonomousSupport] & 1)) {
    return false;
  }

  // Deepest first, so each state's entry names the shallowest chosen state below it.
  uint64_t target = 0;
  unsigned chosen = 0;
  for (int state = identify[kIdentifyPowerStates]; state >= 0; --state) {
    plan.table[state] = target;

    const auto *descriptor =
        identify + kIdentifyPowerStateDescriptors + state * kPowerStateDescriptorSize;
    if (!(descriptor[3] & kPowerStateNonOperational)) {
      continue;
    }

    uint32_t entry = 0;
    uint32_t exit = 0;
    memcpy(&entry, descriptor + 4, sizeof(entry));
    memcpy(&exit, descriptor + 8, sizeof(exit));
    if (exit > kSlowStateLatency) {
      continue;
    }

    auto latency = uint64_t{entry} + exit;
    uint32_t idle = 0;
    if ((latency <= kQuickStateLatency) && !(chosen & 1)) {
      idle = kQuickIdle;
      chosen |= 1 | 2;
    } else if ((latency <= kSlowStateLatency) && !(chosen & 2)) {
      idle = kSlowIdle;
      chosen |= 2;
    } else {
      continue;
    }

    target = (uint64_t{idle} << 8) | (static_cast<uint64_t>(state) << 3);
    plan.summary = "PS" + std::to_string(state) + " after " + std::to_string(idle) + " ms" +
                   (plan.summary.empty() ? "" : ", ") + plan.summary;
  }

  return target != 0;
}

// An ASCII field of an identify structure, padded with spaces, as text.
std::string identifyText(const uint8_t *at, size_t length) {
  std::string text(reinterpret_cast<const char *>(at), length);
  while (!text.empty() && ((text.back() == ' ') || (text.back() == '\0'))) {
    text.pop_back();
  }
  return text;
}

class Controller;

class SlotAwaiter {
public:
  explicit SlotAwaiter(Controller &controller) : controller_(controller) {}
  bool await_ready();
  void await_suspend(std::coroutine_handle<> handle);
  size_t await_resume() const { return index_; }
  void grant(size_t index);

private:
  Controller &controller_;
  std::coroutine_handle<> handle_;
  size_t index_ = kNoSlot;
};

class Controller;

// What a caller that opens the disk gets.
class BlockService : public rpc::Block::Service {
public:
  explicit BlockService(Controller &controller) : controller_(controller) {}

  base::rpc::Handled info(InfoContext context) override;
  base::rpc::Handled read(ReadContext context) override;
  base::rpc::Handled write(WriteContext context) override;
  base::rpc::Handled flush(FlushContext context) override;
  base::rpc::Handled discard(DiscardContext context) override;

  base::rpc::Handled allocate(AllocateContext context) override {
    block::answerAllocate(buffers_, context);
    co_return;
  }

  base::rpc::Handled release(ReleaseContext context) override {
    block::answerRelease(buffers_, context);
    co_return;
  }

  // The caller went: its buffers go with it, though a transfer still running holds its own until
  // done.
  static void ended(void *state) { static_cast<BlockService *>(state)->buffers_.clear(); }

private:
  Controller &controller_;
  block::Buffers buffers_;
};

// One caller's connection. The server is declared after the service it answers through, so it is
// destroyed first.
struct Caller {
  explicit Caller(Controller &controller) : service(controller) {}

  BlockService service;
  std::unique_ptr<rpc::Block::Server> server;
};

// The manager's side: one Block service and server per connecting caller.
class DeviceServer : public rpc::DeviceProvider::Service {
public:
  DeviceServer(base::Executor &executor, Controller &controller)
      : executor_(executor), controller_(controller) {}

  base::rpc::Handled prepareToStop(PrepareToStopContext context) override;
  base::rpc::Handled suspend(SuspendContext context) override;
  base::rpc::Handled resume(ResumeContext context) override;

  base::rpc::Handled connect(ConnectContext context) override {
    // Callers that have gone, with no call still being answered.
    std::erase_if(callers_, [](const auto &caller) {
      return caller->server->finished() && caller->server->idle();
    });

    auto caller = std::make_unique<Caller>(controller_);
    caller->server = std::make_unique<rpc::Block::Server>(
        executor_, context.paramHandles.client.take(), caller->service);
    caller->server->onEnded(&BlockService::ended, &caller->service);
    caller->server->start();
    callers_.push_back(std::move(caller));
    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  Controller &controller_;
  std::vector<std::unique_ptr<Caller>> callers_;
};

// One controller, and the namespace it serves. The process drives every controller it is bound to,
// each through one of these.
class Controller {
public:
  explicit Controller(base::Executor &executor)
      : executor_(executor), stateLock_(executor), resumed_(executor), devices_(executor, *this) {}

  base::rpc::Handled bind(rpc::DriverProvider::Service::BindContext context) {
    auto description = context.params().getDevice();
    name_ = description.getName().cStr();
    configurationPages_ = base::Pageset(context.paramHandles.registers.release());
    dma_ = base::Pageset(context.paramHandles.dma.release());
    access_ = context.paramHandles.access.take();
    base::Channel told = context.paramHandles.manager.take();

    if (!configurationPages_.valid() || !dma_.valid() || !told.valid() ||
        (description.getDmaSize() != kDmaPoolSize)) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    // For attach, and open until the bind returns.
    base::rpc::Client managerTransport(executor_, std::move(told),
                                       rpc::DeviceManager::kInterfaceId);
    rpc::DeviceManager::Client manager(managerTransport);
    managerTransport.start();

    const char *reason = nullptr;
    try {
      pci_.probe(mapConfiguration(description));
      if (!co_await attach(manager, reason)) {
        base::logDebug("Declining %s: %s.", name_.c_str(), reason);
        context.fail(SystemCallError::kNotFound);
        co_return;
      }

      mapDma(description);
      if (!co_await start(reason)) {
        base::logError("Could not start %s: %s.", name_.c_str(), reason);
        context.fail(SystemCallError::kNotFound);
        co_return;
      }
    } catch (const std::exception &thrown) {
      base::logError("Could not attach %s: %s.", name_.c_str(), thrown.what());
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto pair = base::Channel::create();
    providerServer_ =
        std::make_unique<rpc::DeviceProvider::Server>(executor_, std::move(pair.first), devices_);
    providerServer_->start();

    base::logInfo("Took %s: NVMe %u.%u %s, namespace %u of %llu blocks of %u bytes%s%s%s%s.",
                  name_.c_str(), version_ >> 16, (version_ >> 8) & 0xff, model_.c_str(),
                  namespaceId_, static_cast<unsigned long long>(capacity_), blockSize_,
                  volatileCache_ ? ", write cache" : "", deallocates_ ? ", deallocates" : "",
                  autonomousPowerStates_ ? ", idle to " : "",
                  autonomousPowerStates_ ? powerStates_.summary.c_str() : "");

    context.handles.provider = std::move(pair.second);
    context.reply();
    co_return;
  }

  base::rpc::Handled info(rpc::Block::Service::InfoContext context) {
    context.results().setBlockSize(blockSize_);
    context.results().setBlockCount(capacity_);
    context.results().setReadOnly(false);
    context.results().setMedium(::Medium::NVME);
    context.results().setDiscards(deallocates_);
    context.reply();
    co_return;
  }

  base::rpc::Handled read(rpc::Block::Service::ReadContext context, const block::Buffers &buffers) {
    return transfer(std::move(context), buffers, false);
  }

  base::rpc::Handled write(rpc::Block::Service::WriteContext context,
                           const block::Buffers &buffers) {
    return transfer(std::move(context), buffers, true);
  }

  // A controller without a volatile write cache has nothing to lose, so it is already flushed; one
  // with a cache is sent Flush, which returns once what was written is durable.
  base::rpc::Handled flush(rpc::Block::Service::FlushContext context) {
    if (!volatileCache_) {
      context.reply();
      co_return;
    }

    auto index = co_await SlotAwaiter(*this);
    if (index == kNoSlot) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }

    Command command{};
    command.dword0 = kFlush;
    command.namespaceId = namespaceId_;

    auto status = co_await issueTransfer(index, command);
    if (status != SystemCallError::kSuccess) {
      base::logError("%s failed a flush.", name_.c_str());
      context.fail(status);
      co_return;
    }

    releaseSlot(index);
    context.reply();
    co_return;
  }

  // Dataset Management with Deallocate, naming one range in the slot's payload.
  base::rpc::Handled discard(rpc::Block::Service::DiscardContext context) {
    auto block = context.params().getBlock();
    auto count = context.params().getCount();

    if (!deallocates_) {
      context.fail(SystemCallError::kNoCall);
      co_return;
    }

    if (!count) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }

    if ((block >= capacity_) || (count > capacity_ - block)) {
      context.fail(SystemCallError::kOutOfBounds);
      co_return;
    }

    count = std::min<uint64_t>(count, kDiscardMost / blockSize_);

    auto index = co_await SlotAwaiter(*this);
    if (index == kNoSlot) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }

    auto &slot = slots_[index];
    DatasetRange range{0, static_cast<uint32_t>(count), block};
    memcpy(slot.payload, &range, sizeof(range));

    // Dword 10 is the number of ranges less one.
    Command command{};
    command.dword0 = kDatasetManagement;
    command.namespaceId = namespaceId_;
    command.prp1 = slot.payloadAddress;
    command.dword10 = 0;
    command.dword11 = kDatasetDeallocate;

    auto status = co_await issueTransfer(index, command);
    if (status != SystemCallError::kSuccess) {
      base::logError("%s failed to deallocate %llu blocks at %llu.", name_.c_str(),
                     static_cast<unsigned long long>(count),
                     static_cast<unsigned long long>(block));
      context.fail(status);
      co_return;
    }

    releaseSlot(index);
    context.results().setDiscarded(count);
    context.reply();
    co_return;
  }

private:
  friend class SlotAwaiter;

  volatile uint8_t *mapConfiguration(::Device::Reader description) {
    auto extent =
        static_cast<size_t>(description.getRegisterOffset() + description.getRegisterSize());
    auto rounded = (extent + kPageSize - 1) & ~(kPageSize - 1);
    configurationMapping_ = base::Vmar::reserve(kCurrentAddressSpace, rounded);
    auto mapped = configurationMapping_.map(
        configurationPages_, rounded, MemoryPermissions::kReadWrite,
        MemoryCache::kStrongUncacheable, 0, configurationMapping_.start());
    return reinterpret_cast<volatile uint8_t *>(mapped) + description.getRegisterOffset();
  }

  void mapDma(::Device::Reader description) {
    dmaMapping_ = base::Vmar::reserve(kCurrentAddressSpace, kDmaPoolSize);
    pool_ = reinterpret_cast<uint8_t *>(
        dmaMapping_.map(dma_, kDmaPoolSize, MemoryPermissions::kReadWrite, MemoryCache::kWriteBack,
                        0, dmaMapping_.start()));
    poolAddress_ = description.getDmaAddress();
  }

  // The controller's registers, in the first base address register (3.1.4), and the message its
  // queues signal completions with.
  base::Async<bool> attach(rpc::DeviceManager::Client &manager, const char *&reason) {

    constexpr unsigned kRegisterIndex = 0;
    auto needed = pci_.neededRegisters() | (1u << kRegisterIndex);
    for (unsigned bar = 0; bar < 6; ++bar) {
      if (!(needed & (1u << bar))) {
        continue;
      }

      auto request = manager.regionRequest();
      request.setIndex(1 + bar);
      auto response = co_await request.send();
      if (!response.ok()) {
        reason = "a required base address register was not assigned";
        co_return false;
      }

      auto offset = static_cast<size_t>(response.results().getOffset());
      auto extent = offset + static_cast<size_t>(response.results().getSize());
      auto rounded = (extent + kPageSize - 1) & ~(kPageSize - 1);
      barPages_.emplace_back(response.handles.pages.release());
      barMappings_.push_back(base::Vmar::reserve(kCurrentAddressSpace, rounded));
      auto mapped =
          barMappings_.back().map(barPages_.back(), rounded, MemoryPermissions::kReadWrite,
                                  MemoryCache::kStrongUncacheable, 0, barMappings_.back().start());
      bars_[bar] = reinterpret_cast<volatile uint8_t *>(mapped) + offset;
    }

    registers_ = bars_[kRegisterIndex];
    if (!registers_) {
      reason = "the base address register holding the controller's registers is absent";
      co_return false;
    }

    try {
      interrupt_ = base::InterruptRef::createMessage(access_, messageAddress_, messageData_);
    } catch (const std::exception &) {
      reason = "the function could not be given a message interrupt";
      co_return false;
    }
    if (!pci_.programOneVector(bars_, messageAddress_, messageData_, reason)) {
      co_return false;
    }

    co_return true;
  }

  // Waits for the ready bit to reach `ready`, for at most the time the controller declares.
  base::Async<bool> waitReady(bool ready, const char *&reason) {
    auto timer = base::Timer::create();
    for (uint64_t waited = 0;; waited += kReadyPoll) {
      auto status = read32(registers_, kStatus);
      if (ready && (status & kStatusFatal)) {
        reason = "the controller reported a fatal status while enabling";
        co_return false;
      }

      if (((status & kStatusReady) != 0) == ready) {
        co_return true;
      }

      if (waited >= readyTimeout_) {
        reason = ready ? "the controller did not become ready" : "the controller did not stop";
        co_return false;
      }

      timer.setAfter(std::chrono::microseconds(kReadyPoll));
      (void)co_await base::Awaitable(executor_, timer.handle());
    }
  }

  // Resets the controller, gives it the admin queues, identifies it and its namespace, and creates
  // the one I/O queue pair (3.5.1).
  base::Async<bool> start(const char *&reason) {
    auto capabilities = read64(registers_, kCapabilities);
    version_ = read32(registers_, kVersion);

    if (!(capabilities & kCapabilityNvmCommandSet)) {
      reason = "the controller does not support the NVM command set";
      co_return false;
    }

    // Memory page size 4 KB, the only one the pool is laid out for, which every controller
    // supports unless its minimum is larger.
    if ((capabilities >> 48) & 0xf) {
      reason = "the controller's smallest memory page is larger than 4 KB";
      co_return false;
    }

    readyTimeout_ = std::max<uint64_t>((capabilities >> 24) & 0xff, 1) * 500 * 1000;
    stride_ = size_t{4} << ((capabilities >> 32) & 0xf);
    queueSize_ = static_cast<uint16_t>(
        std::min<unsigned>(kQueueSize, static_cast<unsigned>(capabilities & 0xffff) + 1u));

    if (!co_await enable(reason)) {
      co_return false;
    }

    // Completions arrive by interrupt from here on, admin ones included.
    executor_.spawn(pump());

    const auto *identify = pool_ + kIdentifyOffset;
    Command command{};
    command.dword0 = kIdentify;
    command.dword10 = kIdentifyController;
    if (!co_await admin(command, "identify the controller", reason)) {
      co_return false;
    }

    model_ = identifyText(identify + 24, 40);
    autonomousPowerStates_ = planPowerStates(identify, powerStates_);
    maximumTransfer_ = identify[77] ? (kPageSize << identify[77]) : 0;
    volatileCache_ = identify[525] & 1;

    uint16_t optional = 0;
    memcpy(&optional, identify + kIdentifyOptionalCommands, sizeof(optional));
    deallocates_ = (optional & kOptionalDatasetManagement) != 0;

    uint32_t entryLatency = 0;
    memcpy(&entryLatency, identify + 88, sizeof(entryLatency));
    shutdownTimeout_ = std::clamp<uint64_t>(entryLatency, kShutdownMinimum, kShutdownMaximum);

    // The first active namespace. A controller older than 1.1 cannot list them, and one that
    // refuses is taken to have namespace 1, which is where a single-namespace device keeps it.
    namespaceId_ = 1;
    command = {};
    command.dword0 = kIdentify;
    command.dword10 = kIdentifyActiveNamespaces;
    const char *ignored = nullptr;
    if ((version_ >= 0x10100) && co_await admin(command, "list namespaces", ignored)) {
      uint32_t first = 0;
      memcpy(&first, identify, sizeof(first));
      if (!first) {
        reason = "the controller has no active namespace";
        co_return false;
      }
      namespaceId_ = first;
    }

    command = {};
    command.dword0 = kIdentify;
    command.namespaceId = namespaceId_;
    command.dword10 = kIdentifyNamespace;
    if (!co_await admin(command, "identify the namespace", reason)) {
      co_return false;
    }

    memcpy(&capacity_, identify, sizeof(capacity_));
    auto format = identify[26] & 0xf;
    uint32_t descriptor = 0;
    memcpy(&descriptor, identify + 128 + 4 * format, sizeof(descriptor));
    auto shift = (descriptor >> 16) & 0xff;

    // Metadata changes where data lands in memory, and nothing here asks for it.
    if (descriptor & 0xffff) {
      reason = "the namespace is formatted with metadata";
      co_return false;
    }

    if ((shift < 9) || (shift > 12) || !capacity_) {
      reason = "the namespace's block size is not between 512 bytes and 4 KB";
      co_return false;
    }
    blockSize_ = 1u << shift;

    if (!co_await createQueues(reason)) {
      co_return false;
    }

    if (autonomousPowerStates_) {
      autonomousPowerStates_ = co_await enableAutonomousPowerStates();
    }

    auto slots =
        std::min<size_t>({kMaxSlots, queueSize_ - 1u, (kDmaPoolSize - kPayloadOffset) / kSlotSize});
    slots_.resize(slots);
    for (size_t index = 0; index < slots; ++index) {
      auto &slot = slots_[index];
      auto payload = kPayloadOffset + index * kSlotSize;
      auto list = kPrpListOffset + index * kPrpListSize;
      slot.payload = pool_ + payload;
      slot.payloadAddress = poolAddress_ + payload;
      slot.prpList = reinterpret_cast<uint64_t *>(pool_ + list);
      slot.prpListAddress = poolAddress_ + list;
    }

    co_return true;
  }

  static_assert(kQueuePages * kPageSize == kPayloadOffset);

  // Disables the controller, which resets every queue, gives it fresh admin queues and enables it
  // again (3.5.1). Firmware may have left it enabled, and a controller that was sent a shutdown
  // notification needs this before it runs commands again.
  base::Async<bool> enable(const char *&reason) {
    if (read32(registers_, kConfiguration) & kConfigurationEnable) {
      write32(registers_, kConfiguration, 0);
    }
    if (!co_await waitReady(false, reason)) {
      co_return false;
    }

    // The queues only. The identify buffer and the PRP lists follow them, and a command that brings
    // the controller back after a shutdown has already written its PRP list.
    memset(pool_, 0, kIdentifyOffset);
    setUp(adminSubmission_, kAdminSubmissionOffset, kAdminQueueSize, stride_, 0);
    setUp(adminCompletion_, kAdminCompletionOffset, kAdminQueueSize, stride_, 0);

    write32(registers_, kAdminQueueAttributes,
            (uint32_t{kAdminQueueSize - 1u} << 16) | (kAdminQueueSize - 1u));
    write64(registers_, kAdminSubmissionQueue, adminSubmission_.address);
    write64(registers_, kAdminCompletionQueue, adminCompletion_.address);
    write32(registers_, kConfiguration,
            kConfigurationEnable | kConfigurationSubmissionEntry | kConfigurationCompletionEntry);
    co_return co_await waitReady(true, reason);
  }

  // Lets the drive drop to the planned low-power states on its own when idle. Not required to run,
  // so a refusal is logged and the drive stays in its operational state. Returns whether the drive
  // is using them.
  base::Async<bool> enableAutonomousPowerStates() {
    auto *buffer = pool_ + kIdentifyOffset;
    memcpy(buffer, powerStates_.table.data(), sizeof(powerStates_.table));

    Command command{};
    command.dword0 = kSetFeatures;
    command.dword10 = kFeatureAutonomousPowerStates;
    command.dword11 = 1;
    const char *reason = nullptr;
    if (!co_await admin(command, "enable autonomous power states", reason)) {
      base::logInfo("%s declined autonomous power states.", name_.c_str());
      co_return false;
    }

    // Read back, since a controller may accept the command and keep its own setting.
    command = {};
    command.dword0 = kGetFeatures;
    command.dword10 = kFeatureAutonomousPowerStates;
    if (!co_await admin(command, "read autonomous power states", reason) ||
        !(adminPending_.result & 1)) {
      base::logInfo("%s did not keep autonomous power states enabled.", name_.c_str());
      co_return false;
    }
    co_return true;
  }

  // Asks for one I/O queue pair and creates it, physically contiguous, completions on vector 0.
  base::Async<bool> createQueues(const char *&reason) {
    Command command{};
    command.dword0 = kSetFeatures;
    command.dword10 = kFeatureQueueCount;
    command.dword11 = 0;
    if (!co_await admin(command, "request an I/O queue", reason)) {
      co_return false;
    }

    setUp(submission_, kSubmissionOffset, queueSize_, stride_, kQueueId);
    setUp(completion_, kCompletionOffset, queueSize_, stride_, kQueueId);

    command = {};
    command.dword0 = kCreateCompletionQueue;
    command.prp1 = completion_.address;
    command.dword10 = (uint32_t{queueSize_ - 1u} << 16) | kQueueId;
    command.dword11 = (1u << 1) | 1u;
    if (!co_await admin(command, "create the completion queue", reason)) {
      co_return false;
    }

    command = {};
    command.dword0 = kCreateSubmissionQueue;
    command.prp1 = submission_.address;
    command.dword10 = (uint32_t{queueSize_ - 1u} << 16) | kQueueId;
    command.dword11 = (uint32_t{kQueueId} << 16) | 1u;
    co_return co_await admin(command, "create the submission queue", reason);
  }

public:
  // The machine is about to stop: shut the controller down now, and again whenever it goes idle
  // after being brought back, for kStoppingWindow.
  base::Async<bool> prepareToStop() {
    stoppingUntil_ = now() + kStoppingWindow;
    co_return co_await shutdown(!announced_);
  }

  // Holds new commands, then sends the shutdown notification once the issued ones have finished,
  // as for the machine stopping: the drive flushes its cache and records a clean power loss.
  base::Async<bool> suspend() {
    suspended_ = true;
    (void)co_await shutdown(false);
    co_return true;
  }

  // Waking took the controller's power. It is enabled and given its queues again, as after any
  // shutdown, with its message interrupt and autonomous power states, which a reset clears, and the
  // held commands go through.
  base::Async<bool> resume() {
    const char *reason = nullptr;
    shutDown_ = true;
    auto started = pci_.programOneVector(bars_, messageAddress_, messageData_, reason);
    if (started) {
      started = co_await ready();
    } else {
      base::logError("Could not program %s's interrupt after waking: %s.", name_.c_str(), reason);
    }

    if (started && autonomousPowerStates_) {
      autonomousPowerStates_ = co_await enableAutonomousPowerStates();
    }

    suspended_ = false;
    resumed_.notify();
    co_return started;
  }

private:
  bool outstanding() const {
    for (const auto &slot : slots_) {
      if (slot.pending.issued && !slot.pending.done && !slot.pending.abandoned) {
        return true;
      }
    }
    return false;
  }

  // After a command during the stopping window, shuts the controller down again once nothing has
  // been asked of it for kRenotifyDelay. One is scheduled at a time.
  void renotifyWhenIdle() {
    if (renotifying_ || (now() >= stoppingUntil_)) {
      return;
    }

    renotifying_ = true;
    executor_.spawn(renotify());
  }

  base::Task renotify() {
    auto timer = base::Timer::create();
    for (;;) {
      auto seen = commands_;
      timer.setAfter(std::chrono::microseconds(kRenotifyDelay));
      (void)co_await base::Awaitable(executor_, timer.handle());

      if (shutDown_ || stopped_ || (now() >= stoppingUntil_)) {
        break;
      }

      if ((seen == commands_) && !outstanding()) {
        (void)co_await shutdown(false);
        break;
      }
    }

    renotifying_ = false;
  }

  // Sends the normal shutdown notification (3.6.2) once the commands already issued have finished,
  // and waits for the controller to report it complete. Commands arriving meanwhile wait, and bring
  // the controller back afterwards; see ready(). Returns whether the controller reported it.
  //
  // The first is logged at info; the repeats the stopping window brings are logged at debug.
  base::Async<bool> shutdown(bool announce) {
    auto held = co_await stateLock_.lock();
    if (!registers_ || !completion_.entries || stopped_ || shutDown_) {
      co_return shutDown_;
    }

    quiescing_ = true;
    auto timer = base::Timer::create();
    auto started = now();

    while (outstanding() && !stopped_ && (now() - started < kCommandTimeout)) {
      timer.setAfter(std::chrono::microseconds(kReadyPoll));
      (void)co_await base::Awaitable(executor_, timer.handle());
    }

    auto configuration = read32(registers_, kConfiguration);
    write32(registers_, kConfiguration,
            (configuration & ~kConfigurationShutdownMask) | kConfigurationShutdownNormal);

    auto notified = now();
    auto complete = false;
    while (!(complete = ((read32(registers_, kStatus) & kStatusShutdownMask) ==
                         kStatusShutdownComplete)) &&
           (now() - notified < shutdownTimeout_)) {
      timer.setAfter(std::chrono::microseconds(kReadyPoll));
      (void)co_await base::Awaitable(executor_, timer.handle());
    }

    // Either way the controller now needs a reset before its next command.
    shutDown_ = true;
    quiescing_ = false;
    if (complete) {
      base::log(announce ? base::LogLevel::kInfo : base::LogLevel::kDebug,
                "%s is shut down (%llu ms).", name_.c_str(),
                static_cast<unsigned long long>((now() - notified) / 1000));
      announced_ = true;
    } else {
      base::logWarning("%s did not finish shutting down in %llu ms.", name_.c_str(),
                       static_cast<unsigned long long>(shutdownTimeout_ / 1000));
    }

    co_return complete;
  }

  // Called before each command. After a shutdown notification the controller runs nothing until it
  // is reset, and the machine may not stop after all, or a program may still fault a page in from
  // the disk before it does, so the next command brings the controller back. Commands arriving
  // while the notification is under way wait for it to finish first.
  base::Async<bool> ready() {
    if (!quiescing_ && !shutDown_) {
      co_return true;
    }

    auto held = co_await stateLock_.lock();
    if (!shutDown_) {
      co_return !stopped_;
    }

    // The pump must not read the I/O queue while it is being reset: its head and phase are stale.
    completion_.entries = nullptr;
    const char *reason = nullptr;
    if (!co_await enable(reason) || !co_await createQueues(reason)) {
      base::logError("Could not bring %s back after its shutdown: %s.", name_.c_str(), reason);
      stop();
      co_return false;
    }

    // A command abandoned before the reset will never complete now, so its slot is free.
    for (size_t index = 0; index < slots_.size(); ++index) {
      if (slots_[index].pending.abandoned) {
        releaseSlot(index);
      }
    }

    shutDown_ = false;
    base::logDebug("%s was asked for more after its shutdown, and is running again.",
                   name_.c_str());
    co_return true;
  }

  void setUp(SubmissionQueue &queue, size_t offset, uint16_t size, size_t stride, uint16_t id) {
    queue.entries = pool_ + offset;
    queue.address = poolAddress_ + offset;
    queue.size = size;
    queue.tail = 0;
    queue.doorbell =
        reinterpret_cast<volatile uint32_t *>(registers_ + kDoorbells + (2 * id) * stride);
  }

  void setUp(CompletionQueue &queue, size_t offset, uint16_t size, size_t stride, uint16_t id) {
    queue.entries = pool_ + offset;
    queue.address = poolAddress_ + offset;
    queue.size = size;
    queue.head = 0;
    queue.phase = 1;
    queue.doorbell =
        reinterpret_cast<volatile uint32_t *>(registers_ + kDoorbells + (2 * id + 1) * stride);
  }

  // Places a command at the tail and tells the controller. The entry is written before the doorbell
  // that hands it over, and nothing may be reordered across that.
  void submit(SubmissionQueue &queue, const Command &command) {
    memcpy(queue.entries + queue.tail * kSubmissionEntrySize, &command, sizeof(command));
    queue.tail = static_cast<uint16_t>((queue.tail + 1) % queue.size);
    std::atomic_thread_fence(std::memory_order_seq_cst);
    *queue.doorbell = queue.tail;
  }

  // Issues one admin command and waits for it. Only bind issues these, one at a time, so the admin
  // queue has one command identifier in use.
  base::Async<bool> admin(Command command, const char *what, const char *&reason) {
    adminPending_ = {};
    adminPending_.busy = true;
    adminPending_.issued = true;
    adminPending_.deadline = now() + kCommandTimeout;

    // Identify writes its answer through PRP1; the other admin commands here ignore it.
    command.prp1 = command.prp1 ? command.prp1 : poolAddress_ + kIdentifyOffset;
    submit(adminSubmission_, command);
    watch();

    co_await PendingAwaiter(adminPending_, stopped_);

    auto &pending = adminPending_;
    if (stopped_ || pending.timedOut || pending.status) {
      base::logDebug("%s could not %s: status %#x%s.", name_.c_str(), what, pending.status,
                     pending.timedOut ? ", timed out" : "");
      reason = pending.timedOut ? "an admin command timed out" : "an admin command failed";
      co_return false;
    }

    co_return true;
  }

  // Issues a slot's command and waits for it. On success the caller still holds the slot; on any
  // failure the slot has been released, or kept back while the controller still owns it.
  base::Async<SystemCallError> issueTransfer(size_t index, Command command) {
    while (suspended_) {
      co_await resumed_;
    }

    if (!co_await ready()) {
      releaseSlot(index);
      co_return SystemCallError::kCanceled;
    }

    auto &slot = slots_[index];
    auto &pending = slot.pending;
    pending.issued = true;
    pending.done = false;
    pending.timedOut = false;
    pending.deadline = now() + kCommandTimeout;
    command.dword0 |= static_cast<uint32_t>(index) << 16;
    ++commands_;
    submit(submission_, command);
    watch();

    co_await PendingAwaiter(pending, stopped_);
    if (stoppingUntil_) {
      renotifyWhenIdle();
    }

    if (stopped_) {
      releaseSlot(index);
      co_return SystemCallError::kCanceled;
    }

    if (pending.timedOut) {
      base::logError("%s did not complete a command in %llu seconds.", name_.c_str(),
                     static_cast<unsigned long long>(kCommandTimeout / 1000000));
      pending.abandoned = true;
      co_return SystemCallError::kUnexpected;
    }

    if (pending.status) {
      base::logError("%s failed a command with status %#x.", name_.c_str(), pending.status);
      releaseSlot(index);
      co_return SystemCallError::kUnexpected;
    }

    co_return SystemCallError::kSuccess;
  }

  // The buffers are the calling connection's, which outlive the call: a connection's service is
  // destroyed only once no call to it is being answered.
  template <typename Context>
  base::rpc::Handled transfer(Context context, const block::Buffers &buffers, bool writing) {
    auto block = context.params().getBlock();
    auto count = context.params().getCount();
    auto offset = context.params().getOffset();

    if (!count) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }

    if ((block >= capacity_) || (count > capacity_ - block)) {
      context.fail(SystemCallError::kOutOfBounds);
      co_return;
    }

    // At most one slot, and at most what the controller accepts in one command. A caller wanting
    // more asks again from where the returned count leaves off.
    auto most = kSlotSize;
    if (maximumTransfer_ && (maximumTransfer_ < most)) {
      most = maximumTransfer_;
    }
    count = std::min<uint32_t>(count, static_cast<uint32_t>(most / blockSize_));

    auto length = static_cast<size_t>(count) * blockSize_;
    std::shared_ptr<block::Buffer> buffer;
    if (auto found = buffers.find(context.params().getBuffer(), offset, length, buffer);
        found != SystemCallError::kSuccess) {
      context.fail(found);
      co_return;
    }

    auto index = co_await SlotAwaiter(*this);
    if (index == kNoSlot) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }

    auto &slot = slots_[index];

    // The controller never sees the buffer, whose pages' addresses are unknown here; it is the
    // other end of the copy through the pool.
    if (writing) {
      memcpy(slot.payload, buffer->base() + offset, length);
    }

    // The buffer is contiguous, so its first page is PRP1 and the rest are either PRP2 itself or a
    // list PRP2 points to (4.1.1).
    Command command{};
    command.dword0 = writing ? kWrite : kRead;
    command.namespaceId = namespaceId_;
    command.prp1 = slot.payloadAddress;
    auto pages = (length + kPageSize - 1) / kPageSize;
    if (pages == 2) {
      command.prp2 = slot.payloadAddress + kPageSize;
    } else if (pages > 2) {
      for (size_t page = 1; page < pages; ++page) {
        slot.prpList[page - 1] = slot.payloadAddress + page * kPageSize;
      }
      command.prp2 = slot.prpListAddress;
    }
    command.dword10 = static_cast<uint32_t>(block);
    command.dword11 = static_cast<uint32_t>(block >> 32);
    command.dword12 = count - 1;

    auto status = co_await issueTransfer(index, command);
    if (status != SystemCallError::kSuccess) {
      base::logError("%s failed a %s of %u blocks at %llu.", name_.c_str(),
                     writing ? "write" : "read", count, static_cast<unsigned long long>(block));
      context.fail(status);
      co_return;
    }

    if (!writing) {
      memcpy(buffer->base() + offset, slot.payload, length);
    }

    releaseSlot(index);
    context.results().setTransferred(count);
    context.reply();
    co_return;
  }

  size_t takeSlot() {
    for (size_t index = 0; index < slots_.size(); ++index) {
      if (!slots_[index].pending.busy) {
        slots_[index].pending = {};
        slots_[index].pending.busy = true;
        return index;
      }
    }
    return kNoSlot;
  }

  // Hands a free slot straight to the longest waiter, so a transfer arriving in between cannot take
  // the slot someone was woken for. See VirtioBlock's SlotAwaiter.
  void releaseSlot(size_t index) {
    auto &pending = slots_[index].pending;
    pending = {};
    pending.busy = true;

    if (waiting_.empty()) {
      pending.busy = false;
      return;
    }

    auto *next = waiting_.front();
    waiting_.pop_front();
    next->grant(index);
  }

  void complete(Pending &pending) {
    pending.done = true;
    if (pending.waiter) {
      auto waiter = pending.waiter;
      pending.waiter = {};
      executor_.ready(waiter);
    }
  }

  // Starts the watchdog if it is not running. Called after issuing a command, so an idle controller
  // has no timer waking the driver.
  void watch() {
    if (!watching_) {
      watching_ = true;
      executor_.spawn(watchdog());
    }
  }

  // Gives up on every command past its deadline, waking its issuer, and ends once no command is
  // waited on. It sleeps until the earliest deadline, and every command issued while it sleeps has
  // a later one, so one timer serves them all.
  base::Task watchdog() {
    auto timer = base::Timer::create();
    while (!stopped_) {
      auto earliest = ~uint64_t{0};
      auto live = [](const Pending &pending) {
        return pending.issued && !pending.done && !pending.abandoned;
      };
      if (live(adminPending_)) {
        earliest = adminPending_.deadline;
      }
      for (const auto &slot : slots_) {
        if (live(slot.pending)) {
          earliest = std::min(earliest, slot.pending.deadline);
        }
      }
      if (earliest == ~uint64_t{0}) {
        break;
      }

      auto at = now();
      if (earliest > at) {
        timer.setAfter(std::chrono::microseconds(earliest - at));
        (void)co_await base::Awaitable(executor_, timer.handle());
        at = now();
      }

      auto expire = [&](Pending &pending) {
        if (live(pending) && (at >= pending.deadline)) {
          pending.timedOut = true;
          complete(pending);
        }
      };

      expire(adminPending_);
      for (auto &slot : slots_) {
        expire(slot.pending);
      }
    }

    watching_ = false;
  }

  // Takes every entry the controller has posted, then tells it how far it was read.
  template <typename Apply> void drain(CompletionQueue &queue, Apply apply) {
    auto advanced = false;
    for (;;) {
      const auto *entry = reinterpret_cast<const volatile Completion *>(
          queue.entries + queue.head * kCompletionEntrySize);
      uint16_t status = entry->status;
      if ((status & 1) != queue.phase) {
        break;
      }

      // The phase bit is written last, so the rest of the entry is read only after it.
      std::atomic_thread_fence(std::memory_order_seq_cst);
      apply(static_cast<uint16_t>(entry->commandId), static_cast<uint16_t>(status >> 1),
            static_cast<uint32_t>(entry->result));

      if (++queue.head == queue.size) {
        queue.head = 0;
        queue.phase ^= 1;
      }
      advanced = true;
    }

    if (advanced) {
      std::atomic_thread_fence(std::memory_order_seq_cst);
      *queue.doorbell = queue.head;
    }
  }

  // Delivers completions from both queues, which share the one vector.
  base::Task pump() {
    for (;;) {
      auto status = co_await base::Awaitable(executor_, interrupt_);
      if (status != SystemCallError::kSuccess) {
        base::logWarning("Waiting for %s's interrupt failed with %ld.", name_.c_str(),
                         static_cast<long>(status));
        stop();
        co_return;
      }

      // The kernel object before the queues. Acknowledging discards every arrival counted so far
      // and a message interrupt is not raised again for an entry already posted, so a completion
      // posted between a drain and a later acknowledgement would wait for some other command's
      // interrupt. Acknowledged first, an entry posted during the drains raises one more wake,
      // which finds it or finds it already taken. The controller holds no level to lower, so
      // nothing re-enters.
      interrupt_.acknowledge();

      drain(adminCompletion_, [this](uint16_t, uint16_t result, uint32_t value) {
        if (adminPending_.issued && !adminPending_.done) {
          adminPending_.status = result;
          adminPending_.result = value;
          complete(adminPending_);
        }
      });

      // The I/O queue exists only once start() has created it, and the admin commands before that
      // raise the same vector.
      if (!completion_.entries) {
        continue;
      }

      drain(completion_, [this](uint16_t id, uint16_t result, uint32_t value) {
        if (id >= slots_.size() || !slots_[id].pending.issued) {
          base::logWarning("%s completed command %u, which is not outstanding.", name_.c_str(), id);
          return;
        }

        auto &pending = slots_[id].pending;
        if (pending.abandoned) {
          releaseSlot(id);
          return;
        }

        if (!pending.done) {
          pending.status = result;
          pending.result = value;
          complete(pending);
        }
      });
    }
  }

  // Fails everything outstanding and everything to come, since nothing will deliver completions.
  void stop() {
    stopped_ = true;
    for (auto &slot : slots_) {
      if (slot.pending.waiter) {
        complete(slot.pending);
      }
    }
    if (adminPending_.waiter) {
      complete(adminPending_);
    }
    while (!waiting_.empty()) {
      auto *next = waiting_.front();
      waiting_.pop_front();
      next->grant(kNoSlot);
    }
  }

  base::Executor &executor_;
  std::string name_;
  pci::Function pci_;
  base::Pageset configurationPages_;
  base::Vmar configurationMapping_;
  std::vector<base::Pageset> barPages_;
  std::vector<base::Vmar> barMappings_;
  volatile uint8_t *bars_[6] = {};
  volatile uint8_t *registers_ = nullptr;
  // The kernel's record of the device, through which its message interrupt is allocated and which
  // holds its DMA pool.
  base::Device access_;
  base::Interrupt interrupt_;
  base::Pageset dma_;
  base::Vmar dmaMapping_;
  uint8_t *pool_ = nullptr;
  uint64_t poolAddress_ = 0;

  uint32_t version_ = 0;
  uint64_t readyTimeout_ = 0;
  uint64_t shutdownTimeout_ = kShutdownMinimum;
  size_t stride_ = 4;
  uint16_t queueSize_ = 0;

  // Held by a shutdown notification and by bringing the controller back after one, so the two never
  // overlap and a command waits for whichever is under way.
  base::AsyncMutex stateLock_;

  // Set while a shutdown notification waits for outstanding commands, and once it has been sent.
  bool quiescing_ = false;
  bool shutDown_ = false;

  // Set between suspend and resume. A command issued meanwhile waits in `resumed_` rather than
  // bringing the controller back, as one does after a stop's shutdown.
  bool suspended_ = false;
  base::Waiters resumed_;
  uint64_t messageAddress_ = 0;
  uint32_t messageData_ = 0;

  // When the stopping window ends, zero until the machine starts stopping; and whether a renotify
  // task is waiting for the controller to go idle, which counts commands to know.
  uint64_t stoppingUntil_ = 0;
  bool renotifying_ = false;

  // Whether the watchdog task is running; see watch().
  bool watching_ = false;
  bool announced_ = false;
  uint64_t commands_ = 0;
  std::string model_;

  // The transitions planned from Identify Controller, and whether the controller is using them.
  PowerStatePlan powerStates_;
  bool autonomousPowerStates_ = false;
  uint32_t namespaceId_ = 0;
  uint64_t capacity_ = 0;
  uint32_t blockSize_ = 0;

  // The most one command may move, from MDTS; zero means the controller sets no limit.
  size_t maximumTransfer_ = 0;
  bool volatileCache_ = false;

  // Whether the controller takes Dataset Management, through which discard deallocates blocks.
  bool deallocates_ = false;

  SubmissionQueue adminSubmission_;
  CompletionQueue adminCompletion_;
  Pending adminPending_;
  SubmissionQueue submission_;
  CompletionQueue completion_;

  // Sized once in start() and never resized, since a transfer holds a reference to its own.
  std::vector<Slot> slots_;
  std::deque<SlotAwaiter *> waiting_;
  bool stopped_ = false;

  DeviceServer devices_;
  std::unique_ptr<rpc::DeviceProvider::Server> providerServer_;
};

base::rpc::Handled DeviceServer::prepareToStop(PrepareToStopContext context) {
  (void)co_await controller_.prepareToStop();
  context.reply();
  co_return;
}

base::rpc::Handled DeviceServer::suspend(SuspendContext context) {
  (void)co_await controller_.suspend();
  context.reply();
  co_return;
}

base::rpc::Handled DeviceServer::resume(ResumeContext context) {
  if (!co_await controller_.resume()) {
    context.fail(SystemCallError::kUnexpected);
    co_return;
  }
  context.reply();
  co_return;
}

base::rpc::Handled BlockService::info(InfoContext context) {
  return controller_.info(std::move(context));
}

base::rpc::Handled BlockService::read(ReadContext context) {
  return controller_.read(std::move(context), buffers_);
}

base::rpc::Handled BlockService::write(WriteContext context) {
  return controller_.write(std::move(context), buffers_);
}

base::rpc::Handled BlockService::flush(FlushContext context) {
  return controller_.flush(std::move(context));
}

base::rpc::Handled BlockService::discard(DiscardContext context) {
  return controller_.discard(std::move(context));
}

bool SlotAwaiter::await_ready() {
  if (controller_.stopped_) {
    return true;
  }
  index_ = controller_.takeSlot();
  return index_ != kNoSlot;
}

void SlotAwaiter::await_suspend(std::coroutine_handle<> handle) {
  handle_ = handle;
  controller_.waiting_.push_back(this);
}

void SlotAwaiter::grant(size_t index) {
  index_ = index;
  controller_.executor_.ready(handle_);
}

class Driver : public rpc::DriverProvider::Service {
public:
  explicit Driver(base::Executor &executor) : executor_(executor) {}

  // Kept whether or not the bind succeeds, since a controller that got as far as starting its pump
  // has a task referring to it.
  base::rpc::Handled bind(BindContext context) override {
    controllers_.push_back(std::make_unique<Controller>(executor_));
    return controllers_.back()->bind(std::move(context));
  }

private:
  base::Executor &executor_;
  std::vector<std::unique_ptr<Controller>> controllers_;
};

class ProviderImplementation : public rpc::Provider::Service {
public:
  ProviderImplementation(base::Executor &executor, Driver &driver)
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
  Driver &driver_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace
} // namespace desktop::nvme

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

  desktop::nvme::Driver driver(executor);
  desktop::nvme::ProviderImplementation answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
  server.start();

  executor.run();

  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}

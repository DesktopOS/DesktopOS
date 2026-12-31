/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   NVMe controllers
 *   Desktop Drivers
 **********************************************************/
#include "controller.h"

#include "../block/buffers.h"
#include "../block/discards.h"
#include "../block/model.h"
#include "../block/transfers.h"
#include "../block/window.h"
#include "../sensors/sensors.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <base/async.h>
#include <base/channel.h>
#include <base/delivery.h>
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
#include <cstdint>
#include <cstring>
#include <deque>
#include <device.capnp.h>
#include <device.rpc.h>
#include <functional>
#include <memory>
#include <optional>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <string_view>
#include <thread>
#include <unistd.h>
#include <vector>

// An NVMe controller, serving one namespace as Block through several I/O queue pairs, each on a
// thread of its own. See drivers/README.md#nvme.
//
// Register and structure layouts are from the NVM Express Base Specification 2.0 and the NVM
// Command Set Specification 1.0; section numbers below refer to the base specification.
namespace desktop::nvme {
namespace {
constexpr size_t kPageSize = 0x1000;

// The pool the manifest requests is divided into regions, the admin queue's and then one for each
// I/O queue, and what is left is the attachment's. A region holds its queue pair's submission and
// completion queues, a page of PRP lists with one per slot, and then the slots' payloads. Each part
// is page aligned, which the controller requires of a queue's base (3.3.1) and which keeps a PRP
// list inside one page.
constexpr size_t kRegionSubmission = 0x0000;
constexpr size_t kRegionCompletion = 0x1000;
constexpr size_t kRegionPrpLists = 0x2000;
constexpr size_t kRegionPayload = 0x3000;

// The admin queue carries the commands that set the controller up, one at a time through its one
// slot, whose payload is the buffer Identify answers into.
constexpr size_t kAdminSlotSize = kPageSize;
constexpr size_t kAdminRegionSize = kRegionPayload + kAdminSlotSize;

// How much each transfer moves. File system reads are page faults, which wait for a slot rather
// than being refused, as in VirtioBlock. A request costs its round trips through the callers and
// this driver whatever it moves, so a slot holds half of the file system's largest reads, a
// program's code faulted in 256 KB at a time (services/files.md#reading-ahead).
constexpr size_t kSlotSize = 32 * kPageSize;
constexpr size_t kPrpListSize = (kSlotSize / kPageSize) * sizeof(uint64_t);
static_assert(kPageSize % kPrpListSize == 0);

constexpr size_t kSubmissionEntrySize = sizeof(Command);
constexpr size_t kCompletionEntrySize = 16;

constexpr size_t queueRegionSize(const Traits &traits) {
  return kRegionPayload + traits.slots * kSlotSize;
}

// Whether a controller's queues fit where they are put: each in a page, with a PRP list for each
// slot in another, and all of them in the pool. There is an I/O queue for each processor up to
// `queues`, as far as the controller grants them and message interrupts are left: each signals one
// of its own besides the admin queue's, and on a PC the kernel has 32 for every device to share. A
// queue of n entries holds at most n - 1 commands (3.3.1.5).
constexpr bool fits(const Traits &traits) {
  return (std::max(traits.entries, traits.adminEntries) * kSubmissionEntrySize <= kPageSize) &&
         (traits.firstIdentifier + traits.slots < traits.entries) &&
         (traits.slots * kPrpListSize <= kRegionPayload - kRegionPrpLists) &&
         (kAdminRegionSize + traits.queues * queueRegionSize(traits) <= kDmaPoolSize);
}
static_assert(fits(Traits()));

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

// The most ranges one Dataset Management names: 256, which fill the one page prp1 points at.
constexpr size_t kDatasetRanges = kPageSize / sizeof(DatasetRange);
static_assert(kDatasetRanges == 256);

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

// Identify Controller fields giving, in kelvin, the composite temperature from which the drive
// warns that it is too hot, and the one from which it may lose data or turn itself off. Zero for
// none.
constexpr size_t kIdentifyWarningTemperature = 266;
constexpr size_t kIdentifyCriticalTemperature = 268;

// The SMART / Health Information log page (5.16.1.3), of the whole controller, and the fields read
// from it. Temperatures are 16 bits in kelvin, zero for a sensor the drive does not have. The
// counts and the hours are 128 bits, of which the low half is enough; the rest are 32 bits.
constexpr uint32_t kLogHealth = 0x02;
constexpr uint32_t kWholeController = 0xffffffff;
constexpr size_t kHealthSize = 512;
constexpr size_t kHealthTemperature = 1;
constexpr size_t kHealthPowerCycles = 112;
constexpr size_t kHealthHours = 128;
constexpr size_t kHealthUnsafeShutdowns = 144;
constexpr size_t kHealthWarningMinutes = 192;
constexpr size_t kHealthCriticalMinutes = 196;
constexpr size_t kHealthSensors = 200;
constexpr size_t kHealthSensorCount = 8;
constexpr size_t kHealthLightThrottleSeconds = 224;
constexpr size_t kHealthHeavyThrottleSeconds = 228;

// How long what the drive measures is kept, so that reading it does not keep the drive from the
// low-power state it enters after kSlowIdle.
constexpr uint64_t kHealthPeriod = 10ull * 1000 * 1000;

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

// One command's share of its queue's region: its data buffer and the PRP list describing it.
struct Slot {
  Pending pending;
  uint8_t *payload = nullptr;
  uint64_t payloadAddress = 0;
  uint64_t *prpList = nullptr;
  uint64_t prpListAddress = 0;
};

constexpr size_t kNoSlot = ~size_t{0};

// How an issued command ended. A command that failed or timed out reports kUnexpected, with the
// controller's status or `timedOut` saying which.
struct Outcome {
  SystemCallError error = SystemCallError::kSuccess;
  uint16_t status = 0;
  uint32_t result = 0;
  bool timedOut = false;
};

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

// A temperature field, in kelvin, as thousandths of a degree Celsius, or none where it is zero.
std::optional<int64_t> celsius(const uint8_t *structure, size_t offset) {
  uint16_t kelvin = 0;
  memcpy(&kelvin, structure + offset, sizeof(kelvin));
  return kelvin ? std::optional((int64_t{kelvin} - 273) * 1000) : std::nullopt;
}

// What the health log page says of the drive's heat and power. The times spent too hot are left out
// while they are zero, as they are on a drive that has not been or does not count them.
std::vector<sensors::Reading> healthReadings(const uint8_t *health, std::optional<int64_t> warning,
                                             std::optional<int64_t> critical) {
  std::vector<sensors::Reading> readings;
  auto temperature = [&](const std::string &name, size_t offset, std::optional<int64_t> high,
                         std::optional<int64_t> limit) {
    if (auto value = celsius(health, offset)) {
      readings.push_back({.name = name,
                          .kind = ::SensorKind::TEMPERATURE,
                          .value = *value,
                          .text = {},
                          .high = high,
                          .critical = limit});
    }
  };
  temperature("Drive", kHealthTemperature, warning, critical);
  for (size_t index = 0; index < kHealthSensorCount; ++index) {
    temperature("Sensor " + std::to_string(index + 1), kHealthSensors + 2 * index, {}, {});
  }

  auto figure = [&](const char *name, ::SensorKind kind, uint64_t value) {
    readings.push_back({.name = name,
                        .kind = kind,
                        .value = static_cast<int64_t>(value),
                        .text = {},
                        .high = {},
                        .critical = {}});
  };
  auto wide = [&](size_t offset) {
    uint64_t value = 0;
    memcpy(&value, health + offset, sizeof(value));
    return value;
  };
  auto tooHot = [&](const char *name, size_t offset, uint64_t seconds) {
    uint32_t value = 0;
    memcpy(&value, health + offset, sizeof(value));
    if (value) {
      figure(name, ::SensorKind::DURATION, value * seconds);
    }
  };
  tooHot("Above the high temperature", kHealthWarningMinutes, 60);
  tooHot("Above the critical temperature", kHealthCriticalMinutes, 60);
  tooHot("Slowed lightly by heat", kHealthLightThrottleSeconds, 1);
  tooHot("Slowed heavily by heat", kHealthHeavyThrottleSeconds, 1);
  figure("Powered on", ::SensorKind::DURATION, wide(kHealthHours) * 3600);
  figure("Power cycles", ::SensorKind::COUNT, wide(kHealthPowerCycles));
  figure("Unsafe shutdowns", ::SensorKind::COUNT, wide(kHealthUnsafeShutdowns));
  return readings;
}

// The namespace served, as bind identified it. Fixed once bind has started the controller.
struct Namespace {
  // What the controller calls itself.
  std::string model;

  uint32_t id = 0;
  uint64_t capacity = 0;
  uint32_t blockSize = 0;

  // The most one command may move, from MDTS; zero means the controller sets no limit.
  size_t maximumTransfer = 0;
  bool volatileCache = false;

  // Whether the controller takes Dataset Management, through which discard deallocates blocks.
  bool deallocates = false;

  // Whether nothing is written to it, whatever a caller asks.
  bool readOnly = false;
};

class Controller;
class Queue;

class SlotAwaiter {
public:
  explicit SlotAwaiter(Queue &queue) : queue_(queue) {}
  bool await_ready();
  void await_suspend(std::coroutine_handle<> handle);
  size_t await_resume() const { return index_; }
  void grant(size_t index);

private:
  Queue &queue_;
  std::coroutine_handle<> handle_;
  size_t index_ = kNoSlot;
};

// What a caller that opens the disk gets, the whole disk or a window onto it. Its commands go
// through the I/O queue it was assigned.
class BlockService : public rpc::Block::Service {
public:
  BlockService(Queue &queue, block::Window window) : queue_(queue), window_(std::move(window)) {}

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

  base::rpc::Handled openWindow(OpenWindowContext context) override;

  base::rpc::Handled closeWindow(CloseWindowContext context) override {
    block::answerCloseWindow(opened_, context);
    co_return;
  }

  // The caller went: its buffers go with it, though a transfer still running holds its own until
  // done, the windows it opened close, and its queue has one caller fewer.
  static void ended(void *state);

private:
  Queue &queue_;
  block::Window window_;
  block::Windows opened_;
  block::Buffers buffers_;
};

// One caller's connection. The server is declared after the service it answers through, so it is
// destroyed first.
struct Caller {
  Caller(Queue &queue, block::Window window) : service(queue, std::move(window)) {}

  BlockService service;
  std::unique_ptr<rpc::Block::Server> server;
};

// The manager's side. Each connecting caller is handed to an I/O queue, which serves it.
class DeviceServer : public rpc::DeviceProvider::Service {
public:
  explicit DeviceServer(Controller &controller) : controller_(controller) {}

  base::rpc::Handled prepareToStop(PrepareToStopContext context) override;
  base::rpc::Handled suspend(SuspendContext context) override;
  base::rpc::Handled resume(ResumeContext context) override;
  base::rpc::Handled connect(ConnectContext context) override;

private:
  Controller &controller_;
};

// A submission and completion queue pair and the slots whose commands it carries. The admin queue
// is one, with a single slot, on the controller's thread. Each I/O queue serves the callers
// assigned to it, on its executor: its own thread's when it has a vector of its own, and the
// controller's when it shares the admin queue's. Everything here is used only on that executor's
// thread, except what is atomic, and the controller changes the rest only there; see
// Controller::onThread.
class Queue {
public:
  // Its commands' identifiers count up from `firstIdentifier`. They go to `linear` if it is one's
  // that takes each at the entry of its identifier.
  Queue(Controller &controller, base::Executor &executor, const std::string &name,
        const Namespace &disk, uint16_t id, uint16_t vector, uint16_t firstIdentifier,
        Attachment *linear)
      : controller_(controller), executor_(executor), name_(name), disk_(disk), id_(id),
        vector_(vector), firstIdentifier_(firstIdentifier), linear_(linear) {}

  uint16_t id() const { return id_; }
  base::Executor &executor() const { return executor_; }

  // The interrupt vector its completions raise.
  uint16_t vector() const { return vector_; }
  uint16_t size() const { return submission_.size; }
  uint64_t submissionAddress() const { return submission_.address; }
  uint64_t completionAddress() const { return completion_.address; }
  const Slot &slot(size_t index) const { return slots_[index]; }

  // Callers assigned to it, which the controller balances. A caller joins on the controller's
  // thread and leaves on the queue's.
  size_t callers() const { return callers_.load(std::memory_order_relaxed); }
  void join() { callers_.fetch_add(1, std::memory_order_relaxed); }
  void leave() { callers_.fetch_sub(1, std::memory_order_relaxed); }

  // Answers a connecting caller, on the queue's thread: the Device Manager's, which reaches the
  // whole disk, or a window another caller opened.
  void serve(base::Channel client, block::Window window) {
    auto channel = std::make_shared<base::Channel>(std::move(client));
    executor_.post([this, channel, window = std::move(window)] {
      // Callers that have gone, with no call still being answered.
      std::erase_if(served_, [](const auto &caller) {
        return caller->server->finished() && caller->server->idle();
      });

      auto caller = std::make_unique<Caller>(*this, window);
      caller->server =
          std::make_unique<rpc::Block::Server>(executor_, std::move(*channel), caller->service);
      caller->server->onEnded(&BlockService::ended, &caller->service);
      caller->server->start();
      served_.push_back(std::move(caller));
    });
  }

  // Lays the queue pair and `slots` slots of `slotSize` out in the region at `offset` in the pool.
  void place(uint8_t *pool, uint64_t poolAddress, size_t offset, uint16_t size, size_t slots,
             size_t slotSize, volatile uint8_t *registers, size_t stride) {
    submission_.entries = pool + offset + kRegionSubmission;
    submission_.address = poolAddress + offset + kRegionSubmission;
    submission_.size = size;
    submission_.doorbell =
        reinterpret_cast<volatile uint32_t *>(registers + kDoorbells + (2 * id_) * stride);
    completion_.entries = pool + offset + kRegionCompletion;
    completion_.address = poolAddress + offset + kRegionCompletion;
    completion_.size = size;
    completion_.doorbell =
        reinterpret_cast<volatile uint32_t *>(registers + kDoorbells + (2 * id_ + 1) * stride);

    slots_.resize(slots);
    for (size_t index = 0; index < slots; ++index) {
      auto &slot = slots_[index];
      auto payload = offset + kRegionPayload + index * slotSize;
      auto list = offset + kRegionPrpLists + index * kPrpListSize;
      slot.payload = pool + payload;
      slot.payloadAddress = poolAddress + payload;
      slot.prpList = reinterpret_cast<uint64_t *>(pool + list);
      slot.prpListAddress = poolAddress + list;
    }
  }

  // Empties both queues before the controller is given them: after each reset for the admin queue,
  // and before each creation for an I/O queue. The queues only: a command that brings the
  // controller back after a shutdown has already written its PRP list and payload.
  void reset() {
    live_ = false;
    memset(submission_.entries, 0, kPageSize);
    memset(completion_.entries, 0, kPageSize);
    submission_.tail = 0;
    completion_.head = 0;
    completion_.phase = 1;
  }

  // Whether the pump reads its completions. Not while the controller is being reset and the queue
  // given to it again, since its head and phase are stale until then.
  void retire() { live_ = false; }
  void created() { live_ = true; }

  base::rpc::Handled info(rpc::Block::Service::InfoContext context, const block::Window &window) {
    if (auto status = window.usable(); status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.results().setBlockSize(disk_.blockSize);
    context.results().setBlockCount(window.blocks(disk_.capacity));
    context.results().setReadOnly(window.readOnly());
    context.results().setMedium(::Medium::NVME);
    context.results().setModel(disk_.model.c_str());
    context.results().setDiscards(disk_.deallocates && !window.readOnly());
    context.results().setMaximumTransfer(static_cast<uint32_t>(mostPerCall()));
    context.reply();
    co_return;
  }

  // The most one command moves: a slot, or less if the controller says so.
  size_t mostTransfer() const {
    auto most = kSlotSize;
    if (disk_.maximumTransfer && (disk_.maximumTransfer < most)) {
      most = disk_.maximumTransfer;
    }
    return most;
  }

  // The most one read or write moves, which Block.info reports: as many commands as the largest
  // buffer a caller borrows holds, sent at once from as many slots, so a caller moving a whole
  // buffer makes one call rather than one per slot.
  size_t mostPerCall() const { return mostTransfer() * (block::kLargestBuffer / kSlotSize); }

  // The disk's size in blocks, for a window's bounds.
  uint64_t capacity() const { return disk_.capacity; }

  // Serves a window a caller of this queue opened, on the queue with the fewest callers.
  void open(base::Channel client, block::Window window);

  base::rpc::Handled read(rpc::Block::Service::ReadContext context, const block::Buffers &buffers,
                          const block::Window &window) {
    auto list = context.params().getSegments();
    if (!list.size() || (list.size() > block::kMostReadSegments)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }

    std::vector<Segment> segments;
    segments.reserve(list.size());
    for (auto segment : list) {
      if (!segment.getCount()) {
        context.fail(SystemCallError::kInvalid);
        co_return;
      }
      segments.push_back({segment.getBlock(), segment.getCount(), segment.getOffset()});
    }

    auto moved = co_await transfer(context.params().getBuffer(), std::move(segments), buffers,
                                   window, false);
    if (moved.status != SystemCallError::kSuccess) {
      context.fail(moved.status);
      co_return;
    }
    context.results().setTransferred(moved.blocks);
    context.reply();
    co_return;
  }

  base::rpc::Handled write(rpc::Block::Service::WriteContext context, const block::Buffers &buffers,
                           const block::Window &window) {
    auto params = context.params();
    if (!params.getCount()) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }

    auto moved = co_await transfer(params.getBuffer(),
                                   {{params.getBlock(), params.getCount(), params.getOffset()}},
                                   buffers, window, true);
    if (moved.status != SystemCallError::kSuccess) {
      context.fail(moved.status);
      co_return;
    }
    context.results().setTransferred(moved.blocks);
    context.reply();
    co_return;
  }

  // A controller without a volatile write cache has nothing to lose, so it is already flushed; one
  // with a cache is sent Flush, which returns once what was written is durable. Flush covers every
  // command the controller completed before it, whichever queue carried them.
  base::rpc::Handled flush(rpc::Block::Service::FlushContext context) {
    if (!disk_.volatileCache || disk_.readOnly) {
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
    command.namespaceId = disk_.id;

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

  // Dataset Management with Deallocate, naming as many of the ranges as one command takes in the
  // slot's payload.
  base::rpc::Handled discard(rpc::Block::Service::DiscardContext context,
                             const block::Window &window) {
    if (!disk_.deallocates || window.readOnly()) {
      context.fail(SystemCallError::kNoCall);
      co_return;
    }

    std::vector<block::Range> ranges;
    if (auto status =
            block::placeDiscards(context.params().getRanges(), window, disk_.capacity, ranges);
        status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }

    auto index = co_await SlotAwaiter(*this);
    if (index == kNoSlot) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }

    auto &slot = slots_[index];
    size_t used = 0;
    auto count =
        block::packDiscards(ranges, kDatasetRanges, UINT32_MAX, kDiscardMost / disk_.blockSize,
                            [&](uint64_t first, uint64_t blocks) {
                              DatasetRange range{0, static_cast<uint32_t>(blocks), first};
                              memcpy(slot.payload + used * sizeof(range), &range, sizeof(range));
                              ++used;
                            });

    // Dword 10 is the number of ranges less one.
    Command command{};
    command.dword0 = kDatasetManagement;
    command.namespaceId = disk_.id;
    command.prp1 = slot.payloadAddress;
    command.dword10 = static_cast<uint32_t>(used - 1);
    command.dword11 = kDatasetDeallocate;

    auto status = co_await issueTransfer(index, command);
    if (status != SystemCallError::kSuccess) {
      base::logError("%s failed to deallocate %llu blocks in %zu ranges.", name_.c_str(),
                     static_cast<unsigned long long>(count), used);
      context.fail(status);
      co_return;
    }

    releaseSlot(index);
    context.results().setDiscarded(count);
    context.reply();
    co_return;
  }

  // Issues a slot's command and waits for it. On success the caller still holds the slot, and the
  // completion's result is in the outcome; on any failure the slot has been released, or kept back
  // while the controller still owns it.
  base::Async<Outcome> issue(size_t index, Command command) {
    auto &pending = slots_[index].pending;
    pending.issued = true;
    pending.done = false;
    pending.timedOut = false;
    pending.deadline = now() + kCommandTimeout;
    command.dword0 |= static_cast<uint32_t>(firstIdentifier_ + index) << 16;
    if (!submit(command)) {
      base::logError("%s was not sent command %#x, which it may not be.", name_.c_str(),
                     command.opcode());
      releaseSlot(index);
      co_return Outcome{SystemCallError::kAccessDenied};
    }
    watch();

    co_await PendingAwaiter(pending, stopped_);

    if (stopped_) {
      releaseSlot(index);
      co_return Outcome{SystemCallError::kCanceled};
    }

    if (pending.timedOut) {
      pending.abandoned = true;
      co_return Outcome{SystemCallError::kUnexpected, 0, 0, true};
    }

    if (pending.status) {
      auto status = pending.status;
      releaseSlot(index);
      co_return Outcome{SystemCallError::kUnexpected, status};
    }

    co_return Outcome{SystemCallError::kSuccess, 0, pending.result};
  }

  // A command abandoned before a reset will never complete now, so its slot is free.
  void releaseAbandoned() {
    for (size_t index = 0; index < slots_.size(); ++index) {
      if (slots_[index].pending.abandoned) {
        releaseSlot(index);
      }
    }
  }

  // Takes every entry the controller has posted, then tells it how far they were read.
  void drain() {
    if (!live_) {
      return;
    }

    auto advanced = false;
    for (;;) {
      const auto *entry = reinterpret_cast<const volatile Completion *>(
          completion_.entries + completion_.head * kCompletionEntrySize);
      uint16_t status = entry->status;
      if ((status & 1) != completion_.phase) {
        break;
      }

      // The phase bit is written last, so the rest of the entry is read only after it.
      base::deviceFence();
      deliver(static_cast<uint16_t>(entry->commandId), static_cast<uint16_t>(status >> 1),
              static_cast<uint32_t>(entry->result));

      if (++completion_.head == completion_.size) {
        completion_.head = 0;
        completion_.phase ^= 1;
      }
      advanced = true;
    }

    if (advanced) {
      base::deviceFence();
      *completion_.doorbell = completion_.head;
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
    while (!waiting_.empty()) {
      auto *next = waiting_.front();
      waiting_.pop_front();
      next->grant(kNoSlot);
    }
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

private:
  friend class SlotAwaiter;
  friend class Controller;

  // Issues a transfer's command once the controller can take it. As issue(), and fails the same
  // way if the controller cannot be brought back.
  base::Async<SystemCallError> issueTransfer(size_t index, Command command);

  // Segments of a transfer, in the connection's numbering until placed on the disk.
  struct Segment {
    uint64_t block;
    uint32_t count;
    uint64_t offset;
  };

  // Moves the segments between the disk and the lent buffer `bufferId`, at most mostPerCall() in
  // all: a command per slot's worth, all started at once, each taking a slot as one comes free.
  // Answers what the commands moved in order up to the first that failed, or that one's failure if
  // it was the first. A segment that cannot be placed or does not fit the buffer ends the transfer
  // there the same way.
  //
  // The buffers and window are the calling connection's, which outlive the call: a connection's
  // service is destroyed only once no call to it is being answered.
  base::Async<block::Moved> transfer(uint32_t bufferId, std::vector<Segment> segments,
                                     const block::Buffers &buffers, const block::Window &window,
                                     bool writing) {
    struct Piece {
      uint64_t block;
      uint32_t count;
      size_t offset;
      std::shared_ptr<block::Buffer> buffer;
    };

    auto budget = static_cast<uint32_t>(mostPerCall() / disk_.blockSize);
    auto each = static_cast<uint32_t>(mostTransfer() / disk_.blockSize);
    auto refused = SystemCallError::kSuccess;
    std::vector<Piece> pieces;
    for (auto &segment : segments) {
      if (!budget) {
        break;
      }

      auto count = std::min(segment.count, budget);
      auto at = segment.block;
      std::shared_ptr<block::Buffer> buffer;
      auto status = window.place(segment.block, count, disk_.capacity, writing, at);
      if (status == SystemCallError::kSuccess) {
        status = buffers.find(bufferId, segment.offset,
                              static_cast<size_t>(count) * disk_.blockSize, buffer);
      }
      if (status != SystemCallError::kSuccess) {
        refused = status;
        break;
      }

      for (uint32_t done = 0; done < count; done += each) {
        pieces.push_back({at + done, std::min(each, count - done),
                          segment.offset + size_t{done} * disk_.blockSize, buffer});
      }
      budget -= count;
    }

    if (pieces.empty()) {
      co_return block::Moved{refused, 0};
    }

    std::vector<std::unique_ptr<base::Async<SystemCallError>>> started;
    started.reserve(pieces.size());
    for (const auto &piece : pieces) {
      started.emplace_back(new base::Async<SystemCallError>(
          transferSlot(piece.block, piece.count, piece.buffer, piece.offset, writing)));
    }

    uint32_t transferred = 0;
    auto failed = SystemCallError::kSuccess;
    for (size_t index = 0; index < started.size(); ++index) {
      auto status = co_await *started[index];
      if ((status == SystemCallError::kSuccess) && (failed == SystemCallError::kSuccess)) {
        transferred += pieces[index].count;
      } else if (failed == SystemCallError::kSuccess) {
        failed = status;
      }
    }

    if (!transferred) {
      co_return block::Moved{failed, 0};
    }
    co_return block::Moved{SystemCallError::kSuccess, transferred};
  }

  // Moves `count` blocks at `block` to or from a slot's payload. The payload is contiguous, so its
  // first page is PRP1 and the rest are either PRP2 itself or a list PRP2 points to (4.1.1).
  Command transferCommand(Slot &slot, uint8_t opcode, uint64_t block, uint32_t count) const {
    Command command{};
    command.dword0 = opcode;
    command.namespaceId = disk_.id;
    command.prp1 = slot.payloadAddress;
    auto pages = (size_t{count} * disk_.blockSize + kPageSize - 1) / kPageSize;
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
    return command;
  }

  // One command of a transfer, through a slot: at most mostTransfer() bytes between `count` blocks
  // at `block` and the caller's buffer at `offset`.
  base::Async<SystemCallError> transferSlot(uint64_t block, uint32_t count,
                                            std::shared_ptr<block::Buffer> buffer, size_t offset,
                                            bool writing) {
    auto length = static_cast<size_t>(count) * disk_.blockSize;
    auto index = co_await SlotAwaiter(*this);
    if (index == kNoSlot) {
      co_return SystemCallError::kCanceled;
    }

    auto &slot = slots_[index];

    // The controller never sees the buffer, whose pages' addresses are unknown here; it is the
    // other end of the copy through the pool.
    if (writing) {
      memcpy(slot.payload, buffer->base() + offset, length);
    }

    auto status = co_await issueTransfer(
        index, transferCommand(slot, writing ? kWrite : kRead, block, count));
    if (status != SystemCallError::kSuccess) {
      base::logError("%s failed a %s of %u blocks at %llu.", name_.c_str(),
                     writing ? "write" : "read", count, static_cast<unsigned long long>(block));
      co_return status;
    }

    if (!writing) {
      memcpy(buffer->base() + offset, slot.payload, length);
    }

    releaseSlot(index);
    co_return SystemCallError::kSuccess;
  }

  // Reads for the driver itself, on this queue's thread.
  base::Async<std::vector<uint8_t>> readBlocks(uint64_t first, uint32_t count) {
    auto length = size_t{count} * disk_.blockSize;
    if (!count || (length > mostTransfer())) {
      co_return {};
    }
    auto index = co_await SlotAwaiter(*this);
    if (index == kNoSlot) {
      co_return {};
    }

    auto &slot = slots_[index];
    if (co_await issueTransfer(index, transferCommand(slot, kRead, first, count)) !=
        SystemCallError::kSuccess) {
      co_return {};
    }
    std::vector<uint8_t> blocks(slot.payload, slot.payload + length);
    releaseSlot(index);
    co_return blocks;
  }

  // Places a command at the tail and tells the controller. The entry is written before the doorbell
  // that hands it over, and nothing may be reordered across that. Returns false if it may not be
  // sent.
  bool submit(const Command &command) {
    auto at = linear_ ? command.identifier() : submission_.tail;
    memcpy(submission_.entries + at * kSubmissionEntrySize, &command, sizeof(command));
    if (linear_) {
      return linear_->submit(id_, command);
    }
    submission_.tail = static_cast<uint16_t>((submission_.tail + 1) % submission_.size);
    base::deviceFence();
    *submission_.doorbell = submission_.tail;
    return true;
  }

  // Hands one completion to the slot of the command it names.
  void deliver(uint16_t identifier, uint16_t status, uint32_t result) {
    auto id = static_cast<size_t>(identifier) - firstIdentifier_;
    if ((id >= slots_.size()) || !slots_[id].pending.issued) {
      base::logWarning("%s completed command %u on queue %u, which is not outstanding.",
                       name_.c_str(), identifier, id_);
      return;
    }
    if (linear_) {
      linear_->completed(id_, identifier);
    }

    auto &pending = slots_[id].pending;
    if (pending.abandoned) {
      releaseSlot(id);
      return;
    }

    if (!pending.done) {
      pending.status = status;
      pending.result = result;
      complete(pending);
    }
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

  void complete(Pending &pending) {
    pending.done = true;
    if (pending.waiter) {
      auto waiter = pending.waiter;
      pending.waiter = {};
      executor_.ready(waiter);
    }
  }

  // Starts the watchdog if it is not running. Called after issuing a command, so an idle queue has
  // no timer waking the driver.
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
    auto live = [](const Pending &pending) {
      return pending.issued && !pending.done && !pending.abandoned;
    };

    while (!stopped_) {
      auto earliest = ~uint64_t{0};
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

      for (auto &slot : slots_) {
        if (live(slot.pending) && (at >= slot.pending.deadline)) {
          slot.pending.timedOut = true;
          complete(slot.pending);
        }
      }
    }

    watching_ = false;
  }

  Controller &controller_;
  base::Executor &executor_;
  const std::string &name_;
  const Namespace &disk_;
  uint16_t id_;
  uint16_t vector_;
  uint16_t firstIdentifier_;
  Attachment *linear_;
  SubmissionQueue submission_;
  CompletionQueue completion_;
  bool live_ = false;

  // Sized once in place() and never resized, since a command holds a reference to its own.
  std::vector<Slot> slots_;
  std::deque<SlotAwaiter *> waiting_;

  // Whether the watchdog task is running; see watch().
  bool watching_ = false;
  bool stopped_ = false;
  std::atomic<size_t> callers_ = 0;
  std::vector<std::unique_ptr<Caller>> served_;

  // Commands admitted and not yet finished, which a shutdown waits for; see Controller::admit.
  std::atomic<size_t> active_ = 0;
};

// A thread of its own for an I/O queue, running the executor the queue's commands, completions and
// callers are served on. Never stopped, since a controller lasts as long as the process.
struct Worker {
  base::Executor executor;
};

// An interrupt, and the queues whose completions raise it.
struct Vector {
  base::Interrupt interrupt;
  std::vector<Queue *> queues;
};

// One controller, and the namespace it serves. The process drives every controller it is bound to,
// each through one of these.
class Controller {
public:
  Controller(base::Executor &executor, std::unique_ptr<Attachment> attachment)
      : executor_(executor), attachment_(std::move(attachment)), traits_(attachment_->traits()),
        admin_(*this, executor, name_, disk_, 0, 0, 0, linear()), stateLock_(executor),
        resumed_(executor), devices_(*this), sensors_(executor, [this] { return readSensors(); }) {}

  base::rpc::Handled bind(rpc::DriverProvider::Service::BindContext context) {
    auto description = context.params().getDevice();
    name_ = description.getName().cStr();
    base::Pageset registers(context.paramHandles.registers.release());
    base::Interrupt interrupt = context.paramHandles.interrupt.take();
    base::Channel transport = context.paramHandles.transport.take();
    dma_ = base::Pageset(context.paramHandles.dma.release());
    access_ = context.paramHandles.access.take();
    base::Channel told = context.paramHandles.manager.take();

    if (!registers.valid() || !dma_.valid() || !told.valid() || !fits(traits_) ||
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
      mapDma(description);
      auto used = kAdminRegionSize + traits_.queues * queueRegionSize(traits_);
      Bound bound{description,
                  std::move(registers),
                  std::move(interrupt),
                  std::move(transport),
                  access_,
                  {pool_ + used, poolAddress_ + used, kDmaPoolSize - used},
                  name_,
                  [this] { stop(); }};
      if (!co_await attach(std::move(bound), manager, reason)) {
        base::logDebug("Declining %s: %s.", name_.c_str(), reason);
        context.fail(SystemCallError::kNotFound);
        co_return;
      }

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

    auto queues = (queues_.size() == 1) ? std::string("one I/O queue")
                                        : std::to_string(queues_.size()) + " I/O queues";
    base::logInfo(
        "Took %s: NVMe %u.%u %s, namespace %u of %llu blocks of %u bytes, %s%s%s%s%s%s.",
        name_.c_str(), version_ >> 16, (version_ >> 8) & 0xff, disk_.model.c_str(), disk_.id,
        static_cast<unsigned long long>(disk_.capacity), disk_.blockSize, queues.c_str(),
        disk_.readOnly ? ", read only" : "", disk_.volatileCache ? ", write cache" : "",
        disk_.deallocates ? ", deallocates" : "", autonomousPowerStates_ ? ", idle to " : "",
        autonomousPowerStates_ ? powerStates_.summary.c_str() : "");

    context.handles.provider = std::move(pair.second);
    // start() disabled the controller, which resets it, before giving it anything.
    context.results().setReset(true);
    context.results().initPresents(1).set(0, "sensors");
    context.reply();
    co_return;
  }

  // What a caller that opens the disk itself reaches.
  block::Window whole() const {
    return disk_.readOnly ? block::Window::readOnlyDevice() : block::Window();
  }

  // A caller of the drive's `sensors` name.
  void serveSensors(base::Channel client) { sensors_.serve(std::move(client)); }

  // The I/O queue with the fewest callers, for one connecting.
  Queue &assign() {
    auto least = std::min_element(queues_.begin(), queues_.end(), [](const auto &a, const auto &b) {
      return a->callers() < b->callers();
    });
    (*least)->join();
    return **least;
  }

  // Called on a queue's thread before each of its I/O commands, which on success the queue counts
  // as active until it finishes. While the controller is running the command goes straight
  // through. Otherwise the controller's thread decides: a command issued while the controller is
  // suspended waits for it to resume, and one issued after a shutdown brings it back; see ready().
  // Returns false if the controller could not be brought back.
  //
  // The count is raised before `open_` is read, and a shutdown clears `open_` before reading the
  // counts, so either the command sees the shutdown coming or the shutdown waits for the command.
  base::Async<bool> admit(Queue &queue) {
    queue.active_.fetch_add(1);
    if (open_.load()) {
      commands_.fetch_add(1);
      co_return true;
    }
    queue.active_.fetch_sub(1);

    if (&queue.executor() == &executor_) {
      co_return co_await admitHeld(queue);
    }

    base::Delivery<bool> answer(queue.executor());
    executor_.post(
        [this, &queue, sender = answer.sender()] { executor_.spawn(answerAdmit(queue, sender)); });
    auto admitted = co_await answer;
    co_return admitted.value_or(false);
  }

  // Called on a queue's thread once each of its I/O commands has finished.
  void finished() {
    if (stoppingUntil_.load()) {
      executor_.post([this] { renotifyWhenIdle(); });
    }
  }

  // The machine is about to stop: shut the controller down now, and again whenever it goes idle
  // after being brought back, for kStoppingWindow.
  base::Async<bool> prepareToStop() {
    stoppingUntil_.store(now() + kStoppingWindow);
    co_return co_await shutdown(!announced_);
  }

  // Holds new commands, then sends the shutdown notification once the issued ones have finished,
  // as for the machine stopping: the drive flushes its cache and records a clean power loss.
  base::Async<bool> suspend() {
    suspended_ = true;
    updateOpen();
    (void)co_await shutdown(false);
    co_return true;
  }

  // Waking took the controller's power. It is enabled and given its queues again, as after any
  // shutdown, with its message interrupts and autonomous power states, which a reset clears, and
  // the held commands go through.
  base::Async<bool> resume() {
    const char *reason = nullptr;
    shutDown_ = true;
    auto started = attachment_->programInterrupts(reason);
    if (started) {
      started = co_await ready();
    } else {
      base::logError("Could not program %s's interrupts after waking: %s.", name_.c_str(), reason);
    }

    if (started && autonomousPowerStates_) {
      autonomousPowerStates_ = co_await enableAutonomousPowerStates();
    }

    suspended_ = false;
    updateOpen();
    resumed_.notify();
    co_return started;
  }

private:
  // Whether a command may be issued without asking the controller's thread; see admit().
  void updateOpen() { open_.store(!quiescing_ && !shutDown_ && !suspended_ && !stopped_); }

  // admit(), on the controller's thread for a command that could not go straight through.
  base::Async<bool> admitHeld(Queue &queue) {
    while (suspended_) {
      co_await resumed_;
    }

    if (stopped_ || !co_await ready()) {
      co_return false;
    }

    // Counted here, before the queue's thread hears, so a shutdown beginning meanwhile waits for
    // it.
    queue.active_.fetch_add(1);
    commands_.fetch_add(1);
    co_return true;
  }

  base::Task answerAdmit(Queue &queue, base::Delivery<bool>::Sender sender) {
    sender(co_await admitHeld(queue));
  }

  // Runs `work` on the queue's thread and waits for it there, since what the queue's pump and
  // callers use is changed only on that thread. Always returns true.
  base::Async<bool> onThread(Queue &queue, std::function<void()> work) {
    if (&queue.executor() == &executor_) {
      work();
      co_return true;
    }

    base::Delivery<bool> done(executor_);
    queue.executor().post([work = std::move(work), sender = done.sender()] {
      work();
      sender(true);
    });
    (void)co_await done;
    co_return true;
  }

  void mapDma(::Device::Reader description) {
    dmaMapping_ = base::Vmar::reserve(kCurrentAddressSpace, kDmaPoolSize);
    pool_ = reinterpret_cast<uint8_t *>(
        dmaMapping_.map(dma_, kDmaPoolSize, MemoryPermissions::kReadWrite, MemoryCache::kWriteBack,
                        0, dmaMapping_.start()));
    poolAddress_ = description.getDmaAddress();
  }

  // Adds a vector whose interrupt is delivered to `processor`, or returns false if none is left.
  bool addVector(uint32_t processor) {
    auto interrupt = attachment_->addInterrupt(processor);
    if (!interrupt) {
      return false;
    }
    auto vector = std::make_unique<Vector>();
    vector->interrupt = std::move(*interrupt);
    vectors_.push_back(std::move(vector));
    return true;
  }

  // The controller's registers, and the admin queue's interrupt. The I/O queues' are added once the
  // controller says how many it grants.
  base::Async<bool> attach(Bound bound, rpc::DeviceManager::Client &manager, const char *&reason) {
    if (!co_await attachment_->attach(std::move(bound), manager, reason)) {
      co_return false;
    }
    registers_ = attachment_->registers();

    if (!addVector(base::kAnyProcessor)) {
      reason = "the controller could not be given an interrupt";
      co_return false;
    }
    vectors_[0]->queues.push_back(&admin_);
    co_return attachment_->programInterrupts(reason);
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
  // the I/O queue pairs (3.5.1).
  base::Async<bool> start(const char *&reason) {
    if (!co_await attachment_->prepare(reason)) {
      co_return false;
    }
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
        std::min<unsigned>(traits_.entries, static_cast<unsigned>(capabilities & 0xffff) + 1u));
    if (traits_.linear && (queueSize_ < traits_.entries)) {
      reason = "the controller's queues are too short";
      co_return false;
    }
    admin_.place(pool_, poolAddress_, 0, traits_.adminEntries, 1, kAdminSlotSize, registers_,
                 stride_);

    if (!co_await enable(reason)) {
      co_return false;
    }

    // Completions arrive by interrupt from here on, admin ones included.
    executor_.spawn(pump(*vectors_[0], executor_));

    const auto *identify = adminBuffer();
    Command command{};
    command.dword0 = kIdentify;
    command.dword10 = kIdentifyController;
    if (!co_await admin(command, "identify the controller", reason)) {
      co_return false;
    }

    disk_.model = block::modelText(identify + 24, 40);
    autonomousPowerStates_ = !traits_.plain && planPowerStates(identify, powerStates_);
    disk_.maximumTransfer = identify[77] ? (kPageSize << identify[77]) : 0;
    disk_.volatileCache = identify[525] & 1;
    warningTemperature_ = celsius(identify, kIdentifyWarningTemperature);
    criticalTemperature_ = celsius(identify, kIdentifyCriticalTemperature);

    uint16_t optional = 0;
    memcpy(&optional, identify + kIdentifyOptionalCommands, sizeof(optional));
    disk_.deallocates = !traits_.plain && (optional & kOptionalDatasetManagement);

    uint32_t entryLatency = 0;
    memcpy(&entryLatency, identify + 88, sizeof(entryLatency));
    shutdownTimeout_ = std::clamp<uint64_t>(entryLatency, kShutdownMinimum, kShutdownMaximum);

    // The first active namespace. A controller older than 1.1 cannot list them, and one that
    // refuses is taken to have namespace 1, which is where a single-namespace device keeps it.
    disk_.id = 1;
    command = {};
    command.dword0 = kIdentify;
    command.dword10 = kIdentifyActiveNamespaces;
    const char *ignored = nullptr;
    if (!traits_.plain && (version_ >= 0x10100) &&
        co_await admin(command, "list namespaces", ignored)) {
      uint32_t first = 0;
      memcpy(&first, identify, sizeof(first));
      if (!first) {
        reason = "the controller has no active namespace";
        co_return false;
      }
      disk_.id = first;
    }

    command = {};
    command.dword0 = kIdentify;
    command.namespaceId = disk_.id;
    command.dword10 = kIdentifyNamespace;
    if (!co_await admin(command, "identify the namespace", reason)) {
      co_return false;
    }

    memcpy(&disk_.capacity, identify, sizeof(disk_.capacity));
    auto format = identify[26] & 0xf;
    uint32_t descriptor = 0;
    memcpy(&descriptor, identify + 128 + 4 * format, sizeof(descriptor));
    auto shift = (descriptor >> 16) & 0xff;

    // Metadata changes where data lands in memory, and nothing here asks for it.
    if (descriptor & 0xffff) {
      reason = "the namespace is formatted with metadata";
      co_return false;
    }

    if ((shift < 9) || (shift > 12) || !disk_.capacity) {
      reason = "the namespace's block size is not between 512 bytes and 4 KB";
      co_return false;
    }
    disk_.blockSize = 1u << shift;

    if (!co_await setUpQueues(reason)) {
      co_return false;
    }

    if (autonomousPowerStates_) {
      autonomousPowerStates_ = co_await enableAutonomousPowerStates();
    }

    updateOpen();
    disk_.readOnly = !co_await attachment_->mayWrite(
        disk_.blockSize, disk_.capacity,
        [this](uint64_t first, uint32_t count) { return queues_[0]->readBlocks(first, count); });
    co_return true;
  }

  // Disables the controller, which resets every queue, gives it fresh admin queues and enables it
  // again (3.5.1). Firmware may have left it enabled, and a controller that was sent a shutdown
  // notification needs this before it runs commands again.
  base::Async<bool> enable(const char *&reason) {
    admin_.retire();
    if (read32(registers_, kConfiguration) & kConfigurationEnable) {
      write32(registers_, kConfiguration, 0);
    }
    if (!co_await waitReady(false, reason)) {
      co_return false;
    }

    admin_.reset();
    write32(registers_, kAdminQueueAttributes,
            (uint32_t{traits_.adminEntries - 1u} << 16) | (traits_.adminEntries - 1u));
    write64(registers_, kAdminSubmissionQueue, admin_.submissionAddress());
    write64(registers_, kAdminCompletionQueue, admin_.completionAddress());
    write32(registers_, kConfiguration,
            kConfigurationEnable | kConfigurationSubmissionEntry | kConfigurationCompletionEntry);
    if (!co_await waitReady(true, reason)) {
      co_return false;
    }

    admin_.created();
    admin_.releaseAbandoned();
    for (auto &queue : queues_) {
      auto *held = queue.get();
      co_await onThread(*held, [held] { held->releaseAbandoned(); });
    }
    co_return true;
  }

  // Lets the drive drop to the planned low-power states on its own when idle. Not required to run,
  // so a refusal is logged and the drive stays in its operational state. Returns whether the drive
  // is using them.
  base::Async<bool> enableAutonomousPowerStates() {
    memcpy(adminBuffer(), powerStates_.table.data(), sizeof(powerStates_.table));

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
    uint32_t result = 0;
    if (!co_await admin(command, "read autonomous power states", reason, &result) ||
        !(result & 1)) {
      base::logInfo("%s did not keep autonomous power states enabled.", name_.c_str());
      co_return false;
    }
    co_return true;
  }

  // Asks for `count` I/O queue pairs, and reports how many the controller grants, which may be
  // more or fewer (5.27.1.5).
  base::Async<bool> requestQueues(size_t count, size_t &granted, const char *&reason) {
    if (traits_.plain) {
      granted = 1;
      co_return true;
    }
    auto asked = static_cast<uint32_t>(count - 1);
    Command command{};
    command.dword0 = kSetFeatures;
    command.dword10 = kFeatureQueueCount;
    command.dword11 = (asked << 16) | asked;
    uint32_t result = 0;
    if (!co_await admin(command, "request I/O queues", reason, &result)) {
      co_return false;
    }

    granted = size_t{std::min(result & 0xffff, result >> 16)} + 1;
    co_return true;
  }

  // Lays out and creates the I/O queue pairs: one per processor, up to the most it may have and as
  // many as the controller grants and there are interrupts for beyond the admin queue's, each
  // raising its own, delivered to processor n - 1 for queue n, and each on a thread of its own. A
  // controller with one interrupt, as with MSI, has one I/O queue raising the admin queue's, on the
  // controller's thread, and so does one whose further interrupts could not be allocated.
  base::Async<bool> setUpQueues(const char *&reason) {
    auto processors = sysconf(_SC_NPROCESSORS_ONLN);
    auto wanted = std::min<size_t>(traits_.queues, (processors > 0) ? size_t(processors) : 1);
    auto vectors = attachment_->interrupts();
    wanted = (vectors > 1) ? std::min<size_t>(wanted, vectors - 1) : 1;

    size_t granted = 0;
    if (!co_await requestQueues(wanted, granted, reason)) {
      co_return false;
    }
    wanted = std::min(wanted, granted);

    while ((vectors > 1) && (vectors_.size() <= wanted)) {
      if (!addVector(static_cast<uint32_t>(vectors_.size() - 1))) {
        break;
      }
    }

    auto count = std::max<size_t>(vectors_.size() - 1, 1);
    if (count < wanted) {
      base::logInfo("%s has message interrupts for %zu of %zu I/O queues.", name_.c_str(), count,
                    wanted);
    }

    auto slots = std::min<size_t>(traits_.slots, queueSize_ - 1u);
    for (size_t index = 0; index < count; ++index) {
      auto id = static_cast<uint16_t>(index + 1);
      auto vector = static_cast<uint16_t>((vectors_.size() > 1) ? id : 0);
      auto *executor = &executor_;
      if (vector) {
        auto worker = std::make_unique<Worker>();
        if (worker->executor.valid()) {
          executor = &worker->executor;
          std::thread([run = executor] { run->run(); }).detach();
          workers_.push_back(std::move(worker));
        }
      }

      auto queue = std::make_unique<Queue>(*this, *executor, name_, disk_, id, vector,
                                           traits_.firstIdentifier, linear());
      queue->place(pool_, poolAddress_, kAdminRegionSize + index * queueRegionSize(traits_),
                   queueSize_, slots, kSlotSize, registers_, stride_);
      vectors_[vector]->queues.push_back(queue.get());
      queues_.push_back(std::move(queue));
    }

    if (!attachment_->programInterrupts(reason)) {
      co_return false;
    }
    for (size_t index = 1; index < vectors_.size(); ++index) {
      auto *vector = vectors_[index].get();
      auto &on = vector->queues.front()->executor();
      on.post([this, vector, &on] { on.spawn(pump(*vector, on)); });
    }

    for (auto &queue : queues_) {
      if (!co_await createQueue(*queue, reason)) {
        co_return false;
      }
    }
    co_return true;
  }

  // Gives the controller the I/O queues again after a reset, which deleted them.
  base::Async<bool> createQueues(const char *&reason) {
    size_t granted = 0;
    if (!co_await requestQueues(queues_.size(), granted, reason)) {
      co_return false;
    }

    if (granted < queues_.size()) {
      reason = "the controller granted fewer I/O queues than before";
      co_return false;
    }

    for (auto &queue : queues_) {
      if (!co_await createQueue(*queue, reason)) {
        co_return false;
      }
    }
    co_return true;
  }

  // Creates one I/O queue pair, physically contiguous, completions raising the queue's vector.
  base::Async<bool> createQueue(Queue &queue, const char *&reason) {
    co_await onThread(queue, [&queue] { queue.reset(); });

    Command command{};
    command.dword0 = kCreateCompletionQueue;
    command.prp1 = queue.completionAddress();
    command.dword10 = (uint32_t{queue.size() - 1u} << 16) | queue.id();
    command.dword11 = (uint32_t{queue.vector()} << 16) | (1u << 1) | 1u;
    if (!co_await admin(command, "create a completion queue", reason)) {
      co_return false;
    }

    command = {};
    command.dword0 = kCreateSubmissionQueue;
    command.prp1 = queue.submissionAddress();
    command.dword10 = (uint32_t{queue.size() - 1u} << 16) | queue.id();
    command.dword11 = (uint32_t{queue.id()} << 16) | 1u;
    if (!co_await admin(command, "create a submission queue", reason)) {
      co_return false;
    }

    co_await onThread(queue, [&queue] { queue.created(); });
    co_return true;
  }

  // Deletes the I/O queue pairs, for a controller that wants them gone before it is shut down. One
  // that refuses is shut down as it is.
  base::Async<bool> deleteQueues() {
    const char *reason = nullptr;
    for (auto &queue : queues_) {
      for (auto opcode : {kDeleteSubmissionQueue, kDeleteCompletionQueue}) {
        Command command{};
        command.dword0 = opcode;
        command.dword10 = queue->id();
        if (!co_await admin(command, "delete a queue", reason)) {
          base::logWarning("%s kept a queue as it was shut down: %s.", name_.c_str(), reason);
          co_return false;
        }
      }
    }
    co_return true;
  }

  // Where Identify answers and Set Features data is placed: the admin queue's one slot.
  uint8_t *adminBuffer() const { return admin_.slot(0).payload; }

  // Issues one admin command and waits for it, reporting its result through `result`. Commands
  // here use the admin buffer through PRP1 unless they name their own.
  base::Async<bool> admin(Command command, const char *what, const char *&reason,
                          uint32_t *result = nullptr) {
    auto index = co_await SlotAwaiter(admin_);
    if (index == kNoSlot) {
      reason = "the controller stopped";
      co_return false;
    }

    command.prp1 = command.prp1 ? command.prp1 : admin_.slot(index).payloadAddress;
    auto outcome = co_await admin_.issue(index, command);
    if (outcome.error != SystemCallError::kSuccess) {
      base::logDebug("%s could not %s: status %#x%s.", name_.c_str(), what, outcome.status,
                     outcome.timedOut ? ", timed out" : "");
      reason = outcome.timedOut ? "an admin command timed out" : "an admin command failed";
      co_return false;
    }

    if (result) {
      *result = outcome.result;
    }
    admin_.releaseSlot(index);
    co_return true;
  }

  // What the drive measures about itself, read again once kHealthPeriod has passed. Nothing while
  // it is suspended or shut down, since a command would bring it back.
  base::Async<sensors::Report> readSensors() {
    // Held throughout, since a shutdown waits only for the I/O queues' commands.
    auto held = co_await stateLock_.lock();
    if (stopped_ || shutDown_ || suspended_) {
      co_return sensors::Report{disk_.model, {}};
    }

    if (healthFailed_ || (healthReadAt_ && (now() - healthReadAt_ < kHealthPeriod))) {
      co_return sensors::Report{disk_.model, health_};
    }
    healthReadAt_ = now();

    Command command{};
    command.dword0 = kGetLogPage;
    command.namespaceId = kWholeController;
    command.dword10 = ((kHealthSize / sizeof(uint32_t) - 1) << 16) | kLogHealth;
    const char *reason = nullptr;
    if (!co_await admin(command, "read its health", reason)) {
      // Not asked again: a command that timed out may still hold the admin queue's one slot, and
      // waiting for it here would hold up a shutdown.
      base::logWarning("Not reading %s's temperature: %s.", name_.c_str(), reason);
      healthFailed_ = true;
      health_.clear();
    } else {
      health_ = healthReadings(adminBuffer(), warningTemperature_, criticalTemperature_);
    }
    co_return sensors::Report{disk_.model, health_};
  }

  // Whether any queue has a command admitted and not yet finished.
  bool outstanding() const {
    return std::any_of(queues_.begin(), queues_.end(),
                       [](const auto &queue) { return queue->active_.load() != 0; });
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
      auto seen = commands_.load();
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
    if (!registers_ || queues_.empty() || stopped_ || shutDown_) {
      co_return shutDown_;
    }

    quiescing_ = true;
    updateOpen();
    auto timer = base::Timer::create();
    auto started = now();

    while (outstanding() && !stopped_ && (now() - started < kCommandTimeout)) {
      timer.setAfter(std::chrono::microseconds(kReadyPoll));
      (void)co_await base::Awaitable(executor_, timer.handle());
    }

    if (traits_.orderly && !stopped_) {
      (void)co_await deleteQueues();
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

    if (traits_.orderly) {
      const char *reason = nullptr;
      write32(registers_, kConfiguration,
              read32(registers_, kConfiguration) & ~kConfigurationEnable);
      if (!co_await waitReady(false, reason)) {
        base::logWarning("%s was not disabled: %s.", name_.c_str(), reason);
      }
    }
    if (!co_await attachment_->release()) {
      base::logWarning("%s was not left as it should be.", name_.c_str());
    }

    // Either way the controller now needs a reset before its next command.
    shutDown_ = true;
    quiescing_ = false;
    updateOpen();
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

    for (auto &queue : queues_) {
      auto *held = queue.get();
      co_await onThread(*held, [held] { held->retire(); });
    }
    const char *reason = nullptr;
    if (!co_await attachment_->prepare(reason) || !co_await enable(reason) ||
        !co_await createQueues(reason)) {
      base::logError("Could not bring %s back after its shutdown: %s.", name_.c_str(), reason);
      stop();
      co_return false;
    }

    shutDown_ = false;
    updateOpen();
    base::logDebug("%s was asked for more after its shutdown, and is running again.",
                   name_.c_str());
    co_return true;
  }

  // Delivers completions from the queues raising one vector, on their executor.
  base::Task pump(Vector &vector, base::Executor &executor) {
    for (;;) {
      auto status = co_await base::Awaitable(executor, vector.interrupt);
      if (status != SystemCallError::kSuccess) {
        base::logWarning("Waiting for %s's interrupt failed with %ld.", name_.c_str(),
                         static_cast<long>(status));
        executor_.post([this] { stop(); });
        co_return;
      }

      // A line stays raised until what raised it has been read, and is raised again by anything
      // that arrives later.
      if (traits_.line) {
        for (auto *queue : vector.queues) {
          queue->drain();
        }
        vector.interrupt.acknowledge();
        continue;
      }

      // The kernel object before the queues. Acknowledging discards every arrival counted so far
      // and a message interrupt is not raised again for an entry already posted, so a completion
      // posted between a drain and a later acknowledgement would wait for some other command's
      // interrupt. Acknowledged first, an entry posted during the drains raises one more wake,
      // which finds it or finds it already taken. The controller holds no level to lower, so
      // nothing re-enters.
      vector.interrupt.acknowledge();

      for (auto *queue : vector.queues) {
        queue->drain();
      }
    }
  }

  // Fails everything outstanding and everything to come, since nothing will deliver completions.
  // Each I/O queue stops on its own thread.
  void stop() {
    stopped_ = true;
    updateOpen();
    admin_.stop();
    for (auto &queue : queues_) {
      auto *held = queue.get();
      held->executor().post([held] { held->stop(); });
    }
  }

  // Who takes this controller's commands at the entries of their identifiers, if it does.
  Attachment *linear() const { return traits_.linear ? attachment_.get() : nullptr; }

  base::Executor &executor_;
  std::string name_;
  // The kernel's record of the device, through which its message interrupts are allocated and
  // which holds its DMA pool. Outlives the attachment, which uses it.
  base::Device access_;
  std::unique_ptr<Attachment> attachment_;
  const Traits traits_;
  volatile uint8_t *registers_ = nullptr;
  base::Pageset dma_;
  base::Vmar dmaMapping_;
  uint8_t *pool_ = nullptr;
  uint64_t poolAddress_ = 0;

  uint32_t version_ = 0;
  uint64_t readyTimeout_ = 0;
  uint64_t shutdownTimeout_ = kShutdownMinimum;
  size_t stride_ = 4;
  uint16_t queueSize_ = 0;
  Namespace disk_;

  // The admin queue, the I/O queues, and the vectors they raise, the admin queue's first. Each is
  // allocated once and never moves, since tasks refer to them.
  Queue admin_;
  std::vector<std::unique_ptr<Worker>> workers_;
  std::vector<std::unique_ptr<Queue>> queues_;
  std::vector<std::unique_ptr<Vector>> vectors_;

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

  // Whether commands may go straight through; see admit().
  std::atomic<bool> open_ = false;

  // When the stopping window ends, zero until the machine starts stopping; and whether a renotify
  // task is waiting for the controller to go idle, which counts commands to know.
  std::atomic<uint64_t> stoppingUntil_ = 0;
  bool renotifying_ = false;
  bool announced_ = false;
  std::atomic<uint64_t> commands_ = 0;

  // Where the drive warns about its temperature and gives up, and what it last said it measures and
  // when. Empty from the first failure on.
  std::optional<int64_t> warningTemperature_;
  std::optional<int64_t> criticalTemperature_;
  std::vector<sensors::Reading> health_;
  uint64_t healthReadAt_ = 0;
  bool healthFailed_ = false;

  // The transitions planned from Identify Controller, and whether the controller is using them.
  PowerStatePlan powerStates_;
  bool autonomousPowerStates_ = false;
  bool stopped_ = false;

  DeviceServer devices_;
  sensors::Provider sensors_;
  std::unique_ptr<rpc::DeviceProvider::Server> providerServer_;
};

base::Async<SystemCallError> Queue::issueTransfer(size_t index, Command command) {
  if (!co_await controller_.admit(*this)) {
    releaseSlot(index);
    co_return SystemCallError::kCanceled;
  }

  auto outcome = co_await issue(index, command);
  active_.fetch_sub(1);
  controller_.finished();

  if (outcome.timedOut) {
    base::logError("%s did not complete a command on queue %u in %llu seconds.", name_.c_str(), id_,
                   static_cast<unsigned long long>(kCommandTimeout / 1000000));
  } else if (outcome.status) {
    base::logError("%s failed a command with status %#x.", name_.c_str(), outcome.status);
  }

  co_return outcome.error;
}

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

base::rpc::Handled DeviceServer::connect(ConnectContext context) {
  auto client = context.paramHandles.client.take();
  if (std::string_view(context.params().getClass().cStr()) == "sensors") {
    controller_.serveSensors(std::move(client));
  } else {
    controller_.assign().serve(std::move(client), controller_.whole());
  }
  context.reply();
  co_return;
}

void BlockService::ended(void *state) {
  auto &service = *static_cast<BlockService *>(state);
  service.buffers_.clear();
  service.opened_.closeAll();
  service.window_.ended();
  service.queue_.leave();
}

base::rpc::Handled BlockService::info(InfoContext context) {
  return queue_.info(std::move(context), window_);
}

base::rpc::Handled BlockService::read(ReadContext context) {
  return queue_.read(std::move(context), buffers_, window_);
}

base::rpc::Handled BlockService::write(WriteContext context) {
  return queue_.write(std::move(context), buffers_, window_);
}

base::rpc::Handled BlockService::openWindow(OpenWindowContext context) {
  block::answerOpenWindow(
      window_, opened_, queue_.capacity(),
      [this](base::Channel client, block::Window window) {
        queue_.open(std::move(client), std::move(window));
      },
      context);
  co_return;
}

void Queue::open(base::Channel client, block::Window window) {
  controller_.assign().serve(std::move(client), std::move(window));
}

base::rpc::Handled BlockService::flush(FlushContext context) {
  return queue_.flush(std::move(context));
}

base::rpc::Handled BlockService::discard(DiscardContext context) {
  return queue_.discard(std::move(context), window_);
}

bool SlotAwaiter::await_ready() {
  if (queue_.stopped_) {
    return true;
  }
  index_ = queue_.takeSlot();
  return index_ != kNoSlot;
}

void SlotAwaiter::await_suspend(std::coroutine_handle<> handle) {
  handle_ = handle;
  queue_.waiting_.push_back(this);
}

void SlotAwaiter::grant(size_t index) {
  index_ = index;
  queue_.executor_.ready(handle_);
}

class Driver : public rpc::DriverProvider::Service {
public:
  Driver(base::Executor &executor, const Attach &attachment)
      : executor_(executor), attachment_(attachment) {}

  // Kept whether or not the bind succeeds, since a controller that got as far as starting its pump
  // has a task referring to it.
  base::rpc::Handled bind(BindContext context) override {
    controllers_.push_back(std::make_unique<Controller>(executor_, attachment_(executor_)));
    return controllers_.back()->bind(std::move(context));
  }

private:
  base::Executor &executor_;
  const Attach &attachment_;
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

int run(const Attach &attachment) {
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

  Driver driver(executor, attachment);
  ProviderImplementation answering(executor, driver);
  rpc::Provider::Server server(executor, base::Channel(provider), answering);
  server.start();

  executor.run();

  base::logError("Executor returned unexpectedly.");
  return 1;
}
} // namespace desktop::nvme

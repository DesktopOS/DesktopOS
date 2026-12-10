/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   HCI over Intel's PCIe transport
 *   Desktop Drivers
 **********************************************************/
#include "pcie.h"

#include <atomic>
#include <base/log.h>
#include <base/timer.h>
#include <cstring>
#include <exception>
#include <utility>

namespace desktop::bluetooth {
namespace {
using namespace std::chrono_literals;

constexpr size_t kPageSize = 0x1000;

// The controller's registers, in BAR 0.
constexpr uint32_t kFunctionControl = 0x024;
constexpr uint32_t kFunctionEnable = 1u << 0;
constexpr uint32_t kMacInit = 1u << 6;
constexpr uint32_t kFunctionInit = 1u << 7;
constexpr uint32_t kBusMasterStatus = 1u << 28;
constexpr uint32_t kBusMasterDisconnect = 1u << 29;
constexpr uint32_t kSoftwareReset = 1u << 31;
constexpr uint32_t kHardwareRevision = 0x028;
constexpr uint32_t kRadioId = 0x09c;

// Where the controller is: which images run, what went wrong, and whether it is ready for D3.
constexpr uint32_t kBootStage = 0x108;
constexpr uint32_t kStageRom = 1u << 0;
constexpr uint32_t kStageIntermediate = 1u << 1;
constexpr uint32_t kStageOperational = 1u << 2;
constexpr uint32_t kStageRomLockdown = 1u << 10;
constexpr uint32_t kStageIntermediateLockdown = 1u << 11;
constexpr uint32_t kStageWarning = 1u << 12;
constexpr uint32_t kStageAborted = 1u << 13;
constexpr uint32_t kStageHalted = 1u << 14;
constexpr uint32_t kStageD3Ready = 1u << 24;

constexpr uint32_t kSleepControl = 0x114;
constexpr uint32_t kStateD0 = 0;
constexpr uint32_t kStateD3Hot = 2;
constexpr uint32_t kStateD3Cold = 3;

constexpr uint32_t kContextLow = 0x118;
constexpr uint32_t kContextHigh = 0x11c;
constexpr uint32_t kImageResponse = 0x12c;
constexpr uint32_t kDoorbellVector = 0x130;
constexpr uint32_t kMailboxReadConfirm = 1u << 4;
constexpr uint32_t kMailboxes = 0x170;
constexpr uint32_t kMailboxStatus = 0x180;
constexpr uint32_t kWritePointer = 0x460;

// The interrupt causes: those of the rings (cause numbers 0 and 1) and the others (32 on).
constexpr uint32_t kRingCauses = 0x2800;
constexpr uint32_t kRingMask = 0x2804;
constexpr uint32_t kOtherCauses = 0x2808;
constexpr uint32_t kOtherMask = 0x280c;
constexpr uint32_t kAutomask = 0x2810;
constexpr uint32_t kCauseVectors = 0x2880;
constexpr uint8_t kNoAutoClear = 0x80;

constexpr uint32_t kCauseTransmitted = 1u << 0;
constexpr uint32_t kCauseReceived = 1u << 1;
constexpr uint32_t kCauseAlive = 1u << 0;
constexpr uint32_t kCauseMailbox = 1u << 1;
constexpr uint32_t kCauseException = 1u << 3;
constexpr uint32_t kCauseTrigger = 1u << 5;

struct Cause {
  uint8_t number;
  uint32_t mask;
  uint32_t bit;
};
// The causes Linux unmasks, each to vector 0.
constexpr Cause kCauses[] = {
    {0x00, kRingMask, kCauseTransmitted}, {0x01, kRingMask, kCauseReceived},
    {0x20, kOtherMask, kCauseAlive},      {0x23, kOtherMask, kCauseException},
    {0x25, kOtherMask, kCauseTrigger},
};

// The type before each packet.
constexpr uint32_t kTypeCommand = 1;
constexpr uint32_t kTypeAcl = 2;
constexpr uint32_t kTypeSco = 3;
constexpr uint32_t kTypeEvent = 4;
constexpr uint32_t kTypeIso = 5;
constexpr size_t kTypeLength = 4;

// The rings: queue 0 carries packets to the controller, 1 from it.
constexpr unsigned kTransmitQueue = 0;
constexpr unsigned kReceiveQueue = 1;
constexpr uint16_t kTransmitCount = 32;
constexpr uint16_t kReceiveCount = 64;
constexpr uint32_t kTransmitDoorbell = 0;
constexpr uint32_t kReceiveDoorbell = 513;
constexpr size_t kBufferSize = 4096;
constexpr uint32_t kBufferSize4K = 4;

// Linux gives the controller all but three receive buffers, which it says avoids a race in the
// firmware.
constexpr unsigned kGivenBuffers = kReceiveCount - 3;

// A received buffer starts with a header whose first two bytes are the packet's length.
constexpr size_t kReceiveHeader = 8;

// The descriptors, index arrays and context in the first page, each at a multiple of 128 bytes.
constexpr size_t kTransmitDescriptors = 0;     // 32 of 16 bytes
constexpr size_t kTransmitCompletions = 0x200; // 32 of 4
constexpr size_t kFreeBuffers = 0x280;         // 64 of 16
constexpr size_t kReceiveCompletions = 0x680;  // 64 of 4
constexpr size_t kTransmitHeads = 0x780;       // the host's: next descriptor or buffer
constexpr size_t kTransmitTails = 0x800;       // the controller's
constexpr size_t kCompletionHeads = 0x880;     // the controller's: next completion
constexpr size_t kCompletionTails = 0x900;     // the host's: completions taken
constexpr size_t kContext = 0x980;
constexpr size_t kPages = 1 + kTransmitCount + kReceiveCount;

// Context information, version 1, which the controller reads when its function starts.
struct [[gnu::packed]] Context {
  uint16_t version;
  uint16_t size;
  uint32_t config;
  uint32_t reserved1[2];
  uint64_t transmitHeads;
  uint64_t transmitTails;
  uint64_t completionHeads;
  uint64_t completionTails;
  uint16_t transmitIndexes;
  uint16_t completionIndexes;
  uint32_t receiveBufferSize;
  uint64_t transmitDescriptors;
  uint64_t transmitCompletions;
  uint16_t transmitDescriptorCount;
  uint16_t transmitCompletionCount;
  uint16_t transmitDescriptorQueue;
  uint16_t transmitCompletionQueue;
  uint64_t freeBuffers;
  uint64_t receiveCompletions;
  uint16_t freeBufferCount;
  uint16_t freeBufferQueue;
  uint16_t receiveCompletionCount;
  uint16_t receiveCompletionQueue;
  uint16_t transmitVector;
  uint16_t completionVector;
  uint32_t reserved2;
  uint64_t debugAddress;
  uint32_t debugSize;
  uint32_t debug;
  uint64_t extensionAddress;
  uint32_t extensionSize;
  uint32_t testParameter;
  uint32_t reserved3[2];
};
static_assert(sizeof(Context) == 38 * 4);
static_assert(kContext + sizeof(Context) <= kPageSize);

// The controller's debug output goes to the Wi-Fi half's collector, as Linux has it, so the host
// gives it no buffers.
constexpr uint32_t kDebugToWifi = 0x06 << 4;

struct [[gnu::packed]] TransmitDescriptor {
  uint8_t type;
  uint16_t size;
  uint8_t reserved1;
  uint64_t address;
  uint32_t reserved2;
};
static_assert(sizeof(TransmitDescriptor) == 16);

struct [[gnu::packed]] FreeBuffer {
  uint32_t tag;
  uint32_t reserved;
  uint64_t address;
};
static_assert(sizeof(FreeBuffer) == 16);

// How long each wait may take, as Linux allows: the alive interrupt after the function starts,
// Intel Reset or HCI Reset, a transmit completion, the move to D0 after booting, and each try of a
// move to or from D3.
constexpr auto kAliveWait = 3000ms;
constexpr auto kTransmitWait = 500ms;
constexpr auto kD0Wait = 2000ms;
constexpr auto kPowerWait = 200ms;
constexpr int kPowerTries = 3;

// Linux waits this long before starting a BlazarIW, whose D0 entry otherwise does not finish in
// time; it waits 10 ms at each step of the reset.
constexpr auto kSettleWait = 50ms;
constexpr auto kResetStep = 10ms;

constexpr uint16_t kIntelReset = 0xfc01;
constexpr uint16_t kHciReset = 0x0c03;

constexpr uint8_t kEventHardwareError = 0x10;
constexpr uint8_t kEventVendor = 0xff;
constexpr uint8_t kVendorDiagnostic = 0x97;

// Events kept for the loader while nothing reads them; the oldest go first.
constexpr size_t kKeptEvents = 64;

// The controller addresses 64 bits.
constexpr uint64_t kDmaLimit = 0;

uint16_t little16(const uint8_t *bytes) {
  return static_cast<uint16_t>(bytes[0] | (bytes[1] << 8));
}
} // namespace

PcieController::PcieController(base::Executor &executor, std::string name)
    : executor_(executor), name_(std::move(name)), changed_(executor), transmitted_(executor),
      arrived_(executor), queued_(executor) {}

// The tasks hold `alive_`, so one finishing after this sees it gone and stops.
PcieController::~PcieController() {
  *alive_ = false;
  wakeAll();
}

void PcieController::wakeAll() {
  changed_.notify();
  transmitted_.notify();
  arrived_.notify();
  queued_.notify();
}

uint32_t PcieController::read(uint32_t offset) const {
  return *reinterpret_cast<volatile uint32_t *>(registers_ + offset);
}

void PcieController::write(uint32_t offset, uint32_t value) {
  *reinterpret_cast<volatile uint32_t *>(registers_ + offset) = value;
}

void PcieController::setBits(uint32_t offset, uint32_t bits) { write(offset, read(offset) | bits); }

void PcieController::clearBits(uint32_t offset, uint32_t bits) {
  write(offset, read(offset) & ~bits);
}

base::Async<bool> PcieController::open(base::Pageset configuration, size_t offset, size_t size,
                                       base::Device access, rpc::DeviceManager::Client &manager) {
  configurationPages_ = std::move(configuration);
  access_ = std::move(access);
  if (!access_.valid() || (size < kPageSize)) {
    co_return false;
  }

  try {
    auto rounded = (offset + size + kPageSize - 1) & ~(kPageSize - 1);
    configurationMapping_ = base::Vmar::reserve(kCurrentAddressSpace, rounded);
    configuration_ = reinterpret_cast<volatile uint8_t *>(configurationMapping_.map(
                         configurationPages_, rounded, MemoryPermissions::kReadWrite,
                         MemoryCache::kStrongUncacheable, 0, configurationMapping_.start())) +
                     offset;
    pci_.probe(configuration_);
  } catch (const std::exception &thrown) {
    base::logError("Could not map %s: %s.", name_.c_str(), thrown.what());
    co_return false;
  }

  // The registers are the first window, which also holds the MSI-X table.
  auto needed = pci_.neededRegisters() | 1u;
  for (unsigned bar = 0; bar < 6; ++bar) {
    if (!(needed & (1u << bar))) {
      continue;
    }
    auto request = manager.regionRequest();
    request.setIndex(1 + bar);
    auto response = co_await request.send();
    if (!response.ok()) {
      base::logWarning("Declining %s: register window %u is missing.", name_.c_str(), bar);
      co_return false;
    }
    try {
      auto at = static_cast<size_t>(response.results().getOffset());
      auto length = static_cast<size_t>(response.results().getSize());
      auto rounded = (at + length + kPageSize - 1) & ~(kPageSize - 1);
      regions_.emplace_back(response.handles.pages.release());
      regionMappings_.push_back(base::Vmar::reserve(kCurrentAddressSpace, rounded));
      auto mapped = regionMappings_.back().map(
          regions_.back(), rounded, MemoryPermissions::kReadWrite, MemoryCache::kStrongUncacheable,
          0, regionMappings_.back().start());
      bars_[bar] = reinterpret_cast<volatile uint8_t *>(mapped) + at;
      if ((bar == 0) && (length < 0x4000)) {
        base::logWarning("Declining %s: its registers are smaller than expected.", name_.c_str());
        co_return false;
      }
    } catch (const std::exception &thrown) {
      base::logError("Could not map %s's register window %u: %s.", name_.c_str(), bar,
                     thrown.what());
      co_return false;
    }
  }
  registers_ = bars_[0];

  try {
    interrupt_ = base::InterruptRef::createMessage(access_, messageAddress_, messageData_);
  } catch (const std::exception &thrown) {
    base::logWarning("Declining %s: it has no message interrupt (%s).", name_.c_str(),
                     thrown.what());
    co_return false;
  }
  if (!programVector()) {
    co_return false;
  }

  try {
    addresses_.resize(kPages);
    memoryPages_ = access_.allocate(kPages * kPageSize, kDmaLimit, addresses_.data());
    memoryMapping_ = base::Vmar::reserve(kCurrentAddressSpace, kPages * kPageSize);
    memory_ = reinterpret_cast<uint8_t *>(
        memoryMapping_.map(memoryPages_, kPages * kPageSize, MemoryPermissions::kReadWrite,
                           MemoryCache::kWriteBack, 0, memoryMapping_.start()));
    std::memset(memory_, 0, kPages * kPageSize);
  } catch (const std::exception &thrown) {
    base::logError("Could not allocate %s's rings: %s.", name_.c_str(), thrown.what());
    co_return false;
  }

  // Stopped, so that nothing a driver before this one gave the controller is used again.
  if (!(co_await resetFunction())) {
    base::logWarning("%s did not reset; its boot stage is %08x.", name_.c_str(), read(kBootStage));
  }
  executor_.spawn(pump());
  executor_.spawn(writePackets());
  base::logInfo("%s is Intel PCIe Bluetooth controller, CNVi %08x, CNVr %08x.", name_.c_str(),
                read(kHardwareRevision), read(kRadioId));
  co_return true;
}

bool PcieController::programVector() {
  const char *reason = nullptr;
  if (!pci_.programOneVector(bars_, messageAddress_, messageData_, reason) || !pci_.usesMsix()) {
    base::logWarning("Declining %s: %s.", name_.c_str(),
                     reason ? reason : "it has no MSI-X interrupt");
    return false;
  }
  return true;
}

base::Async<bool> PcieController::pause(std::chrono::milliseconds length) {
  auto timer = base::Timer::create();
  timer.setAfter(length);
  co_return (co_await base::Awaitable(executor_, timer.handle())) == SystemCallError::kSuccess;
}

// The shared hardware reset of the Bluetooth half: its function stopped, its bus master
// disconnected, then a software reset, after which the boot stage reads zero.
base::Async<bool> PcieController::resetFunction() {
  auto control = read(kFunctionControl);
  control &= ~(kFunctionEnable | kMacInit | kFunctionInit);
  control |= kBusMasterDisconnect;
  write(kFunctionControl, control);
  for (int tries = 0; tries < 3; ++tries) {
    if (read(kFunctionControl) & kBusMasterStatus) {
      break;
    }
    co_await pause(kResetStep);
  }
  co_await pause(kResetStep);

  control = read(kFunctionControl);
  control &= ~(kFunctionEnable | kMacInit | kFunctionInit);
  control |= kSoftwareReset;
  write(kFunctionControl, control);
  co_await pause(kResetStep);
  co_return read(kBootStage) == 0;
}

// The causes Linux uses, each sent through vector 0 and left set until written back; a reset sets
// every mask again.
void PcieController::configureCauses() {
  for (const auto &cause : kCauses) {
    registers_[kCauseVectors + cause.number] = kNoAutoClear;
    clearBits(cause.mask, cause.bit);
  }
}

void PcieController::writeContext() {
  auto base = addresses_[0];
  auto *context = reinterpret_cast<Context *>(memory_ + kContext);
  *context = {};
  context->version = 1;
  context->size = sizeof(Context);
  context->transmitHeads = base + kTransmitHeads;
  context->transmitTails = base + kTransmitTails;
  context->completionHeads = base + kCompletionHeads;
  context->completionTails = base + kCompletionTails;
  context->transmitIndexes = 2;
  context->completionIndexes = 2;
  context->receiveBufferSize = kBufferSize4K;
  context->transmitDescriptors = base + kTransmitDescriptors;
  context->transmitCompletions = base + kTransmitCompletions;
  context->transmitDescriptorCount = kTransmitCount;
  context->transmitCompletionCount = kTransmitCount;
  context->transmitDescriptorQueue = kTransmitQueue;
  context->transmitCompletionQueue = kTransmitQueue;
  context->freeBuffers = base + kFreeBuffers;
  context->receiveCompletions = base + kReceiveCompletions;
  context->freeBufferCount = kReceiveCount;
  context->freeBufferQueue = kReceiveQueue;
  context->receiveCompletionCount = kReceiveCount;
  context->receiveCompletionQueue = kReceiveQueue;
  context->debug = kDebugToWifi;
  std::atomic_thread_fence(std::memory_order_release);
  write(kContextLow, static_cast<uint32_t>(base + kContext));
  write(kContextHigh, static_cast<uint32_t>((base + kContext) >> 32));
}

void PcieController::resetIndexes() {
  for (auto at : {kTransmitHeads, kTransmitTails, kCompletionHeads, kCompletionTails}) {
    auto *indexes = reinterpret_cast<volatile uint16_t *>(memory_ + at);
    indexes[kTransmitQueue] = 0;
    indexes[kReceiveQueue] = 0;
  }
  transmitHead_ = 0;
  receiveHead_ = 0;
}

void PcieController::giveBuffers() {
  for (unsigned i = 0; i < kGivenBuffers; ++i) {
    giveBuffer();
  }
}

// Gives the controller the receive buffer at the host's head and rings its doorbell.
void PcieController::giveBuffer() {
  auto index = receiveHead_;
  auto *free = reinterpret_cast<volatile FreeBuffer *>(memory_ + kFreeBuffers) + index;
  free->tag = index;
  free->reserved = 0;
  free->address = addresses_[1 + kTransmitCount + index];
  receiveHead_ = static_cast<uint16_t>((index + 1) % kReceiveCount);
  reinterpret_cast<volatile uint16_t *>(memory_ + kTransmitHeads)[kReceiveQueue] = receiveHead_;
  std::atomic_thread_fence(std::memory_order_release);
  write(kWritePointer, receiveHead_ | (kReceiveDoorbell << 16));
}

base::Async<bool> PcieController::start() {
  started_ = false;
  faulted_ = false;
  asleep_ = false;
  expecting_ = Expecting::kNothing;
  kept_.clear();
  outgoing_.clear();
  while (transmitting_) {
    co_await transmitted_;
  }

  if (!(co_await resetFunction())) {
    base::logError("%s did not reset; its boot stage is %08x.", name_.c_str(), read(kBootStage));
    co_return false;
  }
  resetIndexes();
  if (!programVector()) {
    co_return false;
  }
  configureCauses();
  writeContext();
  co_await pause(kSettleWait);

  // The function enabled with its MAC, then the function itself, which starts the ROM.
  auto since = alives_;
  auto control = read(kFunctionControl);
  control &= ~(kFunctionInit | kBusMasterDisconnect | kSoftwareReset);
  control |= kFunctionEnable | kMacInit;
  write(kFunctionControl, control);
  setBits(kFunctionControl, kFunctionInit);
  (void)read(kFunctionControl);
  if (!(co_await waitAlive(since, kAliveWait))) {
    base::logError("%s did not start its bootloader; its boot stage is %08x.", name_.c_str(),
                   read(kBootStage));
    co_return false;
  }
  if (!(bootStage_ & kStageRom)) {
    base::logError("%s started without its bootloader; its boot stage is %08x.", name_.c_str(),
                   bootStage_);
    co_return false;
  }
  giveBuffers();
  started_ = true;
  queued_.notify();
  base::logInfo("%s: its bootloader runs.", name_.c_str());
  co_return true;
}

bool PcieController::running() const {
  if (!started_ || faulted_ || asleep_) {
    return false;
  }
  auto stage = read(kBootStage);
  return (stage != 0xffffffff) && (stage & kStageOperational) && !(stage & kStageD3Ready) &&
         !(stage & (kStageAborted | kStageHalted));
}

base::Async<bool> PcieController::waitFor(base::Waiters &waiters, std::function<bool()> done,
                                          std::chrono::milliseconds limit) {
  auto expired = std::make_shared<bool>(false);
  if (!done()) {
    executor_.spawn([](base::Executor &executor, base::Waiters &waiters,
                       std::shared_ptr<bool> expired, std::shared_ptr<bool> alive,
                       std::chrono::milliseconds limit) -> base::Task {
      auto timer = base::Timer::create();
      timer.setAfter(limit);
      (void)co_await base::Awaitable(executor, timer.handle());
      *expired = true;
      if (*alive) {
        waiters.notify();
      }
    }(executor_, waiters, expired, alive_, limit));
  }
  while (!done() && !*expired) {
    co_await waiters;
  }
  co_return done();
}

base::Async<bool> PcieController::waitAlive(uint64_t since, std::chrono::milliseconds limit) {
  (void)co_await waitFor(changed_, [this, since] { return (alives_ != since) || faulted_; }, limit);
  co_return (alives_ != since) && !faulted_;
}

base::Async<bool> PcieController::transmit(uint32_t type, std::vector<uint8_t> bytes) {
  while (transmitting_) {
    co_await transmitted_;
  }
  transmitting_ = true;
  auto sent = co_await transmitOne(type, bytes);
  transmitting_ = false;
  transmitted_.notify();
  co_return sent;
}

base::Async<bool> PcieController::transmitOne(uint32_t type, const std::vector<uint8_t> &bytes) {
  if (!started_ || faulted_ || bytes.empty() || (bytes.size() > kBufferSize - kTypeLength)) {
    co_return false;
  }
  auto opcode = ((type == kTypeCommand) && (bytes.size() >= 3)) ? little16(bytes.data()) : 0;
  auto resets = (opcode == kIntelReset) || (opcode == kHciReset);

  // The type and the packet in the buffer at the head, and a descriptor naming them.
  auto index = transmitHead_;
  auto *buffer = memory_ + (1 + index) * kPageSize;
  for (size_t i = 0; i < kTypeLength; ++i) {
    buffer[i] = static_cast<uint8_t>(type >> (8 * i));
  }
  std::memcpy(buffer + kTypeLength, bytes.data(), bytes.size());
  auto *descriptor =
      reinterpret_cast<volatile TransmitDescriptor *>(memory_ + kTransmitDescriptors) + index;
  descriptor->type = 0;
  descriptor->size = static_cast<uint16_t>(kTypeLength + bytes.size());
  descriptor->reserved1 = 0;
  descriptor->address = addresses_[1 + index];
  descriptor->reserved2 = 0;
  transmitHead_ = static_cast<uint16_t>((index + 1) % kTransmitCount);
  reinterpret_cast<volatile uint16_t *>(memory_ + kTransmitHeads)[kTransmitQueue] = transmitHead_;

  auto since = alives_;
  auto taken = completions_;
  if (resets) {
    expecting_ = (opcode == kIntelReset) ? Expecting::kIntelReset : Expecting::kHciReset;
  }
  std::atomic_thread_fence(std::memory_order_release);
  write(kWritePointer, transmitHead_ | (kTransmitDoorbell << 16));

  (void)co_await waitFor(
      changed_, [this, taken] { return (completions_ != taken) || faulted_; }, kTransmitWait);
  if (completions_ == taken) {
    if (!faulted_) {
      base::logError("%s did not take a packet of type %u in %lld ms.", name_.c_str(), type,
                     static_cast<long long>(kTransmitWait.count()));
    }
    co_return false;
  }
  if (!resets) {
    co_return true;
  }

  // A reset says it finished with the alive interrupt, whose handler gives the controller its
  // receive buffers again if it started the intermediate loader or the operational firmware.
  if (!(co_await waitAlive(since, kAliveWait))) {
    base::logError("%s did not come back from %s.", name_.c_str(),
                   opcode == kIntelReset ? "Intel Reset" : "HCI Reset");
    co_return false;
  }
  co_return true;
}

base::Async<bool> PcieController::send(std::vector<uint8_t> packet, bool) {
  co_return co_await transmit(kTypeCommand, std::move(packet));
}

base::Async<bool> PcieController::boot(std::vector<uint8_t> packet) {
  co_return co_await transmit(kTypeCommand, std::move(packet));
}

// Operational firmware that booted waits in D3 for the host, which moves it to D0 by writing the
// sleep control register; the intermediate loader has no such state.
base::Async<bool> PcieController::booted(bool operational) {
  if (!operational) {
    co_return true;
  }
  auto stage = read(kBootStage);
  if (!(stage & kStageOperational)) {
    base::logError("%s says it booted, but its boot stage is %08x.", name_.c_str(), stage);
    co_return false;
  }
  auto since = alives_;
  expecting_ = Expecting::kNothing;
  write(kSleepControl, kStateD0);
  if (!(co_await waitAlive(since, kD0Wait))) {
    base::logError("%s did not move to D0.", name_.c_str());
    co_return false;
  }
  co_return true;
}

base::Async<std::optional<std::vector<uint8_t>>>
PcieController::event(std::chrono::milliseconds limit) {
  (void)co_await waitFor(arrived_, [this] { return !kept_.empty() || faulted_; }, limit);
  if (kept_.empty()) {
    co_return std::nullopt;
  }
  auto front = std::move(kept_.front());
  kept_.pop_front();
  co_return front;
}

// Asks the controller into `state` and waits for its alive interrupt, then reads whether it got
// there, which the interrupt does not say: three tries, as Linux makes.
base::Async<bool> PcieController::setPower(uint32_t state) {
  for (int tries = 0; tries < kPowerTries; ++tries) {
    auto since = alives_;
    expecting_ = (state == kStateD0) ? Expecting::kD0 : Expecting::kNothing;
    write(kSleepControl, state);
    if (!(co_await waitAlive(since, kPowerWait))) {
      if (faulted_) {
        co_return false;
      }
      base::logWarning("%s did not answer a move to %s.", name_.c_str(),
                       state == kStateD0 ? "D0" : "D3");
    }
    auto stage = read(kBootStage);
    auto d3 = (stage & kStageD3Ready) != 0;
    if ((stage != 0xffffffff) && (d3 == (state != kStateD0))) {
      co_return true;
    }
  }
  co_return false;
}

base::Async<bool> PcieController::sleep(bool idle) {
  asleep_ = true;
  dozing_ = false;
  while (transmitting_) {
    co_await transmitted_;
  }
  if (!started_ || faulted_) {
    co_return false;
  }
  auto slept = co_await setPower(idle ? kStateD3Hot : kStateD3Cold);
  if (!slept) {
    base::logWarning("%s did not enter D3; it will be started again.", name_.c_str());
  }
  dozing_ = slept && idle;
  co_return slept;
}

// Only D3hot is left in place. A controller that did not enter it, or that entered D3cold, which
// loses its power, is started again, as Linux starts one after a suspend to RAM.
base::Async<bool> PcieController::wake() {
  if (!std::exchange(dozing_, false) || !started_ || faulted_) {
    co_return false;
  }
  // The MSI-X table is in the registers, which leaving D3hot may have cleared; and a controller
  // that lost its power reads no operational firmware.
  if (!programVector()) {
    co_return false;
  }
  auto stage = read(kBootStage);
  if ((stage == 0xffffffff) || !(stage & kStageOperational)) {
    base::logInfo("%s lost its firmware while the machine slept.", name_.c_str());
    co_return false;
  }
  configureCauses();
  if (!(co_await setPower(kStateD0))) {
    base::logWarning("%s did not move back to D0.", name_.c_str());
    co_return false;
  }
  // D0 read from the register without its alive interrupt: the buffers are given here.
  if (expecting_ == Expecting::kD0) {
    expecting_ = Expecting::kNothing;
    resetIndexes();
    giveBuffers();
  }
  asleep_ = false;
  queued_.notify();
  co_return true;
}

void PcieController::fault(const char *why) {
  if (faulted_) {
    return;
  }
  faulted_ = true;
  base::logError("%s: %s; boot stage %08x.", name_.c_str(), why, read(kBootStage));
  wakeAll();
  if (error_) {
    error_(pw::Status::Unavailable());
  }
  if (onFault_) {
    onFault_(why);
  }
}

// The controller's single vector: the causes read and written back, the interrupt acknowledged so
// that a cause set after counts as new, and the vector's mask, which the hardware set when it sent
// the message, cleared once all is handled.
base::Task PcieController::pump() {
  auto alive = alive_;
  for (;;) {
    auto status = co_await base::Awaitable(executor_, interrupt_.handle());
    if (!*alive) {
      co_return;
    }
    if (status != SystemCallError::kSuccess) {
      base::logError("Waiting for %s's interrupt failed (%d).", name_.c_str(),
                     static_cast<int>(status));
      co_return;
    }
    auto rings = read(kRingCauses);
    auto others = read(kOtherCauses);
    write(kRingCauses, rings);
    write(kOtherCauses, others);
    interrupt_.acknowledge();
    if ((rings == 0xffffffff) && (others == 0xffffffff)) {
      // The function is unpowered or gone; its registers read all ones.
      continue;
    }

    if (others & kCauseException) {
      fault("the controller raised a hardware exception");
    }
    if (others & kCauseMailbox) {
      handleMailbox();
    }
    if (rings & (kCauseTransmitted | kCauseReceived)) {
      takeCompletions();
      takeReceived();
    }
    if (others & kCauseTrigger) {
      base::logWarning("%s: its firmware reported a debug trigger.", name_.c_str());
    }
    if (others & kCauseAlive) {
      handleAlive();
    }
    write(kAutomask, 1u << 0);
  }
}

// The alive interrupt: the controller reached a boot stage or power state, which whoever asked for
// it reads; or it stopped.
void PcieController::handleAlive() {
  auto stage = read(kBootStage);
  (void)read(kImageResponse);
  if (stage & kStageWarning) {
    base::logWarning("%s warns of trouble; boot stage %08x.", name_.c_str(), stage);
  }
  if (stage & kStageAborted) {
    fault("its firmware stopped");
    return;
  }
  if (stage & (kStageRomLockdown | kStageIntermediateLockdown)) {
    fault("it is locked down");
    return;
  }

  auto refill = false;
  switch (expecting_) {
  case Expecting::kIntelReset:
    refill = (stage & (kStageIntermediate | kStageOperational)) != 0;
    break;
  case Expecting::kHciReset:
    refill = true;
    break;
  case Expecting::kD0:
    refill = !(stage & kStageD3Ready);
    break;
  case Expecting::kNothing:
    break;
  }
  if (refill) {
    expecting_ = Expecting::kNothing;
    resetIndexes();
    giveBuffers();
  }
  bootStage_ = stage;
  ++alives_;
  changed_.notify();
}

// The firmware's mailboxes, which Linux reads for where to find its debug data and which this only
// logs, then acknowledges.
void PcieController::handleMailbox() {
  auto status = read(kMailboxStatus);
  for (unsigned i = 0; i < 4; ++i) {
    if (status & (1u << i)) {
      base::logDebug("%s: mailbox %u holds %08x.", name_.c_str(), i + 1, read(kMailboxes + 4 * i));
    }
  }
  setBits(kDoorbellVector, kMailboxReadConfirm);
}

// Packets the controller took: their completions counted and handed back.
void PcieController::takeCompletions() {
  auto *heads = reinterpret_cast<volatile uint16_t *>(memory_ + kCompletionHeads);
  auto *tails = reinterpret_cast<volatile uint16_t *>(memory_ + kCompletionTails);
  uint16_t head = heads[kTransmitQueue];
  uint16_t tail = tails[kTransmitQueue];
  if (head >= kTransmitCount) {
    base::logError("%s: transmit completion index %u is out of range.", name_.c_str(), head);
    return;
  }
  auto taken = false;
  while (tail != head) {
    tail = static_cast<uint16_t>((tail + 1) % kTransmitCount);
    tails[kTransmitQueue] = tail;
    ++completions_;
    taken = true;
  }
  if (taken) {
    changed_.notify();
  }
}

// Packets the controller sent: each copied out of its buffer, the buffer given back, and then each
// delivered.
void PcieController::takeReceived() {
  auto *heads = reinterpret_cast<volatile uint16_t *>(memory_ + kCompletionHeads);
  auto *tails = reinterpret_cast<volatile uint16_t *>(memory_ + kCompletionTails);
  auto *completions = reinterpret_cast<volatile uint32_t *>(memory_ + kReceiveCompletions);
  uint16_t head = heads[kReceiveQueue];
  uint16_t tail = tails[kReceiveQueue];
  if (head >= kReceiveCount) {
    base::logError("%s: receive completion index %u is out of range.", name_.c_str(), head);
    return;
  }
  std::atomic_thread_fence(std::memory_order_acquire);
  std::vector<std::vector<uint8_t>> received;
  while (tail != head) {
    auto tag = static_cast<uint16_t>(completions[tail] & 0xffff);
    if (tag >= kReceiveCount) {
      base::logError("%s: receive buffer %u is out of range.", name_.c_str(), tag);
      return;
    }
    const auto *buffer = memory_ + (1 + kTransmitCount + tag) * kPageSize;
    auto length = little16(buffer);
    if ((length == 0) || (length > kBufferSize - kReceiveHeader)) {
      base::logWarning("%s sent a packet of %u bytes.", name_.c_str(), length);
    } else {
      received.emplace_back(buffer + kReceiveHeader, buffer + kReceiveHeader + length);
    }
    giveBuffer();
    tail = static_cast<uint16_t>((tail + 1) % kReceiveCount);
    tails[kReceiveQueue] = tail;
  }
  for (const auto &packet : received) {
    deliver(packet.data(), packet.size());
  }
}

// A packet from the controller, its type before it, to Sapphire while a transport is lent, events
// otherwise to the loader. The firmware's diagnostic events are dropped, and an HCI Hardware Error
// is a fault.
void PcieController::deliver(const uint8_t *bytes, size_t length) {
  if (length < kTypeLength) {
    return;
  }
  auto type = static_cast<uint32_t>(bytes[0] | (bytes[1] << 8) | (bytes[2] << 16) |
                                    (static_cast<uint32_t>(bytes[3]) << 24));
  bytes += kTypeLength;
  length -= kTypeLength;
  size_t whole = 0;
  switch (type) {
  case kTypeEvent:
    whole = (length >= 2) ? 2 + bytes[1] : 0;
    break;
  case kTypeAcl:
    whole = (length >= 4) ? 4 + little16(bytes + 2) : 0;
    break;
  case kTypeSco:
    whole = (length >= 3) ? 3 + bytes[2] : 0;
    break;
  case kTypeIso:
    whole = (length >= 4) ? 4 + (little16(bytes + 2) & 0x3fff) : 0;
    break;
  default:
    base::logWarning("%s sent a packet of unknown type %u.", name_.c_str(), type);
    return;
  }
  if ((whole == 0) || (whole > length)) {
    base::logWarning("%s sent a truncated packet of type %u.", name_.c_str(), type);
    return;
  }
  pw::span<const std::byte> packet(reinterpret_cast<const std::byte *>(bytes), whole);

  if (type == kTypeEvent) {
    if ((bytes[0] == kEventVendor) && (whole >= 3) && (bytes[2] == kVendorDiagnostic)) {
      return;
    }
    if (bytes[0] == kEventHardwareError) {
      base::logError("%s reported hardware error %02x.", name_.c_str(), whole >= 3 ? bytes[2] : 0);
    }
    if (running_ && event_) {
      event_(packet);
    } else {
      if (kept_.size() == kKeptEvents) {
        kept_.pop_front();
      }
      kept_.emplace_back(bytes, bytes + whole);
      arrived_.notify();
    }
    if (bytes[0] == kEventHardwareError) {
      fault("the controller reported a hardware error");
    }
    return;
  }
  if (!running_) {
    return;
  }
  if ((type == kTypeAcl) && acl_) {
    acl_(packet);
  } else if ((type == kTypeSco) && sco_) {
    sco_(packet);
  } else if ((type == kTypeIso) && iso_) {
    iso_(packet);
  }
}

// Sapphire's packets, in order, held while the controller sleeps or is not started. One the
// controller does not take is a fault.
base::Task PcieController::writePackets() {
  auto alive = alive_;
  while (*alive) {
    if (outgoing_.empty() || asleep_ || !started_ || faulted_) {
      co_await queued_;
      continue;
    }
    auto packet = std::move(outgoing_.front());
    outgoing_.pop_front();
    auto sent = co_await transmit(packet.type, std::move(packet.bytes));
    if (!*alive) {
      co_return;
    }
    if (!sent && running_) {
      fault("the controller did not take a packet");
    }
  }
}

void PcieController::Initialize(pw::Callback<void(pw::Status)> complete,
                                pw::Callback<void(pw::Status)> error) {
  if (faulted_ || !started_) {
    complete(pw::Status::Unavailable());
    return;
  }
  error_ = std::move(error);
  kept_.clear();
  running_ = true;
  complete(pw::OkStatus());
}

// The transport closing goes away after this, so nothing it gave is called again.
void PcieController::Close(pw::Callback<void(pw::Status)> callback) {
  running_ = false;
  event_ = nullptr;
  acl_ = nullptr;
  sco_ = nullptr;
  iso_ = nullptr;
  error_ = nullptr;
  outgoing_.clear();
  callback(pw::OkStatus());
}

void PcieController::SendCommand(pw::span<const std::byte> command) {
  if (!running_ || faulted_ || command.empty() || (command.size() > kBufferSize - kTypeLength)) {
    return;
  }
  const auto *bytes = reinterpret_cast<const uint8_t *>(command.data());
  outgoing_.push_back({kTypeCommand, std::vector<uint8_t>(bytes, bytes + command.size())});
  queued_.notify();
}

void PcieController::SendAclData(pw::span<const std::byte> data) {
  if (!running_ || faulted_ || data.empty() || (data.size() > kBufferSize - kTypeLength)) {
    return;
  }
  const auto *bytes = reinterpret_cast<const uint8_t *>(data.data());
  outgoing_.push_back({kTypeAcl, std::vector<uint8_t>(bytes, bytes + data.size())});
  queued_.notify();
}

void PcieController::ConfigureSco(ScoCodingFormat, ScoEncoding, ScoSampleRate,
                                  pw::Callback<void(pw::Status)> callback) {
  callback(pw::Status::Unimplemented());
}

void PcieController::ResetSco(pw::Callback<void(pw::Status)> callback) {
  callback(pw::Status::Unimplemented());
}

void PcieController::GetFeatures(pw::Callback<void(FeaturesBits)> callback) {
  callback(FeaturesBits{0});
}

void PcieController::EncodeVendorCommand(
    pw::bluetooth::VendorCommandParameters,
    pw::Callback<void(pw::Result<pw::span<const std::byte>>)> callback) {
  callback(pw::Status::Unimplemented());
}
} // namespace desktop::bluetooth

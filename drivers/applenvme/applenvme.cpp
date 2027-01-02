/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The SSD of an Apple processor
 *   Desktop Drivers
 **********************************************************/
#include "../nvme/controller.h"
#include "../rtkit/coprocessor.h"
#include "guard.h"

#include <algorithm>
#include <base/log.h>
#include <base/rpc/client.h>
#include <base/timer.h>
#include <chrono>
#include <cstring>
#include <devicetree.capnp.h>
#include <devicetree.rpc.h>

// The SSD of an M1 Pro, which is NVMe with a coprocessor for its controller. See
// drivers/README.md#an-apple-processors-ssd.
namespace desktop::nvme {
namespace {
constexpr size_t kPageSize = 0x1000;

// The processor's own page, which what its devices are given is aligned to.
constexpr size_t kLargePage = 0x4000;

// The register that runs the coprocessor, in a window of its own.
constexpr size_t kProcessorControl = 0x44;
constexpr uint32_t kProcessorRun = 1u << 4;
constexpr size_t kProcessorSize = 0x48;

// The controller's registers beyond NVMe's: whether the coprocessor has started, that each command
// is taken at the entry of its identifier, and how many each queue may hold.
constexpr size_t kStarted = 0x1300;
constexpr uint32_t kStartedValue = 0xde71ce55;
constexpr size_t kMostPending = 0x1210;
constexpr size_t kLinear = 0x24908;
constexpr size_t kAdminDoorbell = 0x2490c;
constexpr size_t kTransferDoorbell = 0x24910;

// Its memory filter: how many entries each queue's list has less one, where the lists are, and the
// register that has an entry forgotten, with whether that failed.
constexpr size_t kFilterEntries = 0x28100;
constexpr size_t kAdminFilter = 0x28108;
constexpr size_t kTransferFilter = 0x28110;
constexpr size_t kFilterForget = 0x28118;
constexpr size_t kFilterStatus = 0x28120;
constexpr size_t kRegistersSize = 0x28124;

// An entry of the filter: what memory the command of that identifier may reach, which way, and how
// much, all as the command itself says.
struct FilterEntry {
  uint8_t opcode;
  uint8_t direction;
  uint8_t identifier;
  uint8_t reserved0;
  uint32_t length;
  uint64_t reserved1[2];
  uint64_t prp1;
  uint64_t prp2;
  uint64_t reserved2[11];
};
static_assert(sizeof(FilterEntry) == 128);
constexpr uint8_t kToMemory = 1u << 0;
constexpr uint8_t kFromMemory = 1u << 1;

constexpr uint16_t kEntries = 64;
constexpr size_t kFilterSize = kEntries * sizeof(FilterEntry);
static_assert(kFilterSize <= kLargePage);

// The coprocessor's own filter (`apple,sart`): 16 ranges of memory it may reach besides, in pages.
constexpr size_t kRanges = 16;
constexpr size_t kRangeAllowed = 0x00;
constexpr size_t kRangeStart = 0x40;
constexpr size_t kRangeSize = 0x80;
constexpr uint32_t kAllow = 0xff;
constexpr size_t kRangesSize = 0xc0;

// How long the coprocessor may take to have its controller ready, and how often to look.
constexpr unsigned kLooks = 1000;
constexpr std::chrono::microseconds kLook{1000};

uint32_t read32(volatile uint8_t *base, size_t offset) {
  return *reinterpret_cast<volatile uint32_t *>(base + offset);
}

void write32(volatile uint8_t *base, size_t offset, uint32_t value) {
  *reinterpret_cast<volatile uint32_t *>(base + offset) = value;
}

void write64(volatile uint8_t *base, size_t offset, uint64_t value) {
  write32(base, offset, static_cast<uint32_t>(value));
  write32(base, offset + 4, static_cast<uint32_t>(value >> 32));
}

class AppleAttachment : public Attachment {
public:
  explicit AppleAttachment(base::Executor &executor) : executor_(executor) {}

  Traits traits() const override {
    Traits traits;
    traits.queues = 1;
    traits.slots = 16;
    traits.entries = kEntries;
    traits.adminEntries = kEntries;
    traits.firstIdentifier = 1;
    traits.linear = true;
    traits.line = true;
    traits.plain = true;
    traits.orderly = true;
    return traits;
  }

  base::Async<bool> attach(Bound bound, rpc::DeviceManager::Client &manager,
                           const char *&reason) override {
    if (!bound.transport.valid() || !bound.interrupt.valid()) {
      reason = "it arrived without its node or its interrupt";
      co_return false;
    }
    name_ = bound.name;
    interrupt_ = std::move(bound.interrupt);
    transport_ = std::make_unique<base::rpc::Client>(executor_, std::move(bound.transport),
                                                     rpc::DevicetreeNode::kInterfaceId);
    node_ = std::make_unique<rpc::DevicetreeNode::Client>(*transport_);
    transport_->start();

    controller_ =
        drivers::Registers(std::move(bound.registers), bound.description.getRegisterOffset(),
                           bound.description.getRegisterSize());
    processor_ = co_await drivers::window(manager, 1);
    auto mailbox = co_await drivers::companion(*node_, manager, "mboxes");
    auto filter = co_await drivers::companion(*node_, manager, "apple,sart");
    if ((controller_.size() < kRegistersSize) || (processor_.size() < kProcessorSize) || !mailbox ||
        !filter || (filter->registers.size() < kRangesSize)) {
      reason = "its registers are not all there";
      co_return false;
    }
    filter_ = std::move(*filter);

    // The two queues' lists, and then what the coprocessor asks for.
    auto skipped = (kLargePage - bound.spare.address % kLargePage) % kLargePage;
    if (bound.spare.size < skipped + 3 * kLargePage) {
      reason = "there is no memory for its coprocessor";
      co_return false;
    }
    lists_ = {bound.spare.memory + skipped, bound.spare.address + skipped, 2 * kLargePage};
    shared_ = {lists_.memory + lists_.size, lists_.address + lists_.size,
               (bound.spare.size - skipped - lists_.size) & ~(kLargePage - 1)};

    // Nothing answers before it has power, and a processor that asks stops.
    auto powered = co_await node_->powerOnRequest().send();
    if (!powered.ok()) {
      reason = "it has no power";
      co_return false;
    }

    rtkit::Host host;
    host.allocate = [this](size_t size) { return allocate(size); };
    host.find = [this](uint64_t address, size_t size) { return find(address, size); };
    host.log = [this](const std::string &line) {
      base::logDebug("%s: %s", name_.c_str(), line.c_str());
    };
    coprocessor_ = std::make_unique<rtkit::Coprocessor>(executor_, name_, std::move(*mailbox),
                                                        std::move(host));
    coprocessor_->onFailure(std::move(bound.failed));
    registers_ = controller_.base();
    co_return true;
  }

  // One line, for both queues.
  size_t interrupts() const override { return 1; }
  std::optional<base::Interrupt> addInterrupt(uint32_t) override {
    return interrupt_.valid() ? std::optional(std::move(interrupt_)) : std::nullopt;
  }
  bool programInterrupts(const char *&) override { return true; }

  // Wakes the coprocessor. One that is running was left so by the boot loader, and one that is not
  // was stopped as release() does, or never started: it starts from a reset, which only a
  // coprocessor that was stopped properly comes back from.
  base::Async<bool> prepare(const char *&reason) override {
    if (!coprocessor_->failure().empty()) {
      reason = coprocessor_->failure().c_str();
      co_return false;
    }

    auto running = (read32(processor_.base(), kProcessorControl) & kProcessorRun) != 0;
    if (!running) {
      auto reset = co_await node_->resetRequest().send();
      if (!reset.ok()) {
        reason = "it could not be reset";
        co_return false;
      }
    }

    memset(lists_.memory, 0, lists_.size);
    memset(shared_.memory, 0, shared_.size);
    given_ = 0;
    if (!allowMemory()) {
      reason = "its coprocessor has no room for another range of memory";
      co_return false;
    }
    base::deviceFence();
    if (!running) {
      write32(processor_.base(), kProcessorControl, kProcessorRun);
    }
    if (!co_await coprocessor_->start()) {
      reason = coprocessor_->failure().c_str();
      co_return false;
    }

    auto timer = base::Timer::create();
    for (unsigned looks = 0; read32(registers_, kStarted) != kStartedValue; ++looks) {
      if (looks == kLooks) {
        reason = "its controller did not start";
        co_return false;
      }
      timer.setAfter(kLook);
      (void)co_await base::Awaitable(executor_, timer.handle());
    }

    write32(registers_, kLinear, 1);
    write32(registers_, kMostPending, (uint32_t{kEntries} << 16) | kEntries);
    write32(registers_, kFilterEntries, kEntries - 1);
    write64(registers_, kAdminFilter, lists_.address);
    write64(registers_, kTransferFilter, lists_.address + kLargePage);
    co_return true;
  }

  // Only what is DesktopOS's may be written, as the disk's own table says.
  base::Async<bool> mayWrite(uint32_t blockSize, uint64_t blocks, const ReadBlocks &read) override {
    auto table = co_await read(WriteGuard::kTableStart, WriteGuard::tableBlocks(blockSize));
    if (table.empty() || !guard_.read(table.data(), blockSize, blocks)) {
      base::logWarning("%s has no partition table that checks, so nothing is written to it.",
                       name_.c_str());
      co_return false;
    }
    co_return guard_.any();
  }

  // Puts the coprocessor to sleep and stops it, which is how whatever drives it next expects it.
  base::Async<bool> release() override {
    if (!co_await coprocessor_->stop()) {
      co_return false;
    }
    write32(processor_.base(), kProcessorControl,
            read32(processor_.base(), kProcessorControl) & ~kProcessorRun);
    co_return true;
  }

  bool submit(uint16_t queue, const Command &command) override {
    if (!permits(queue, command) || (command.identifier() >= kEntries)) {
      return false;
    }

    // Data goes from memory to the controller for an odd opcode.
    auto &entry = entryOf(queue, command.identifier());
    memset(&entry, 0, sizeof(entry));
    if (command.prp1) {
      entry.direction = (command.opcode() & 1) ? kFromMemory : kToMemory;
    }
    entry.identifier = static_cast<uint8_t>(command.identifier());
    entry.length = command.dword12;
    entry.prp1 = command.prp1;
    entry.prp2 = command.prp2;
    base::deviceFence();
    write32(registers_, queue ? kTransferDoorbell : kAdminDoorbell, command.identifier());
    return true;
  }

  // The memory is out of the controller's reach before it is used for anything else.
  void completed(uint16_t queue, uint16_t identifier) override {
    if (identifier >= kEntries) {
      return;
    }
    memset(&entryOf(queue, identifier), 0, sizeof(FilterEntry));
    base::deviceFence();
    write32(registers_, kFilterForget, identifier);
    if (auto status = read32(registers_, kFilterStatus)) {
      base::logWarning("%s did not forget the memory of command %u: %#x.", name_.c_str(),
                       identifier, status);
    }
  }

private:
  // What may be sent at all: what finds the disk and reads it, and writes to what is DesktopOS's.
  // Everything else, whoever asks, stops here, just before the controller would see it.
  bool permits(uint16_t queue, const Command &command) const {
    if (queue) {
      switch (command.opcode()) {
      case kRead:
        return true;
      case kFlush:
        return guard_.any();
      case kWrite:
        return guard_.allows((uint64_t{command.dword11} << 32) | command.dword10,
                             uint64_t{command.dword12 & 0xffff} + 1);
      default:
        return false;
      }
    }
    switch (command.opcode()) {
    case kDeleteSubmissionQueue:
    case kCreateSubmissionQueue:
    case kGetLogPage:
    case kDeleteCompletionQueue:
    case kCreateCompletionQueue:
    case kIdentify:
      return true;
    default:
      return false;
    }
  }

  FilterEntry &entryOf(uint16_t queue, uint16_t identifier) const {
    return reinterpret_cast<FilterEntry *>(lists_.memory + (queue ? kLargePage : 0))[identifier];
  }

  std::optional<uint64_t> allocate(size_t size) {
    auto taken = (size + kLargePage - 1) & ~(kLargePage - 1);
    if (!size || (taken > shared_.size - given_)) {
      return std::nullopt;
    }
    auto address = shared_.address + given_;
    given_ += taken;
    return address;
  }

  const volatile uint8_t *find(uint64_t address, size_t size) const {
    if ((address < shared_.address) || (address - shared_.address > shared_.size) ||
        (size > shared_.size - (address - shared_.address))) {
      return nullptr;
    }
    return shared_.memory + (address - shared_.address);
  }

  // Lets the coprocessor reach what it is given. The range may be there from before, since nothing
  // but losing power clears it.
  bool allowMemory() {
    auto *ranges = filter_.registers.base();
    auto start = static_cast<uint32_t>(shared_.address / kPageSize);
    auto pages = static_cast<uint32_t>(shared_.size / kPageSize);
    std::optional<size_t> unused;
    for (size_t index = 0; index < kRanges; ++index) {
      auto at = index * sizeof(uint32_t);
      if (!(read32(ranges, kRangeAllowed + at) & kAllow)) {
        unused = unused.value_or(at);
      } else if ((read32(ranges, kRangeStart + at) == start) &&
                 (read32(ranges, kRangeSize + at) == pages)) {
        return true;
      }
    }
    if (!unused) {
      return false;
    }
    write32(ranges, kRangeStart + *unused, start);
    write32(ranges, kRangeSize + *unused, pages);
    write32(ranges, kRangeAllowed + *unused, kAllow);
    return true;
  }

  base::Executor &executor_;
  std::string name_;
  base::Interrupt interrupt_;
  std::unique_ptr<base::rpc::Client> transport_;
  std::unique_ptr<rpc::DevicetreeNode::Client> node_;
  drivers::Registers controller_;
  drivers::Registers processor_;
  drivers::Companion filter_;
  std::unique_ptr<rtkit::Coprocessor> coprocessor_;

  WriteGuard guard_;

  // The filter's two lists, and the memory the coprocessor is given parts of.
  Spare lists_;
  Spare shared_;
  size_t given_ = 0;
};
} // namespace
} // namespace desktop::nvme

int main(int, char *[], char *[]) {
  using namespace desktop;
  return nvme::run(
      [](base::Executor &executor) { return std::make_unique<nvme::AppleAttachment>(executor); });
}

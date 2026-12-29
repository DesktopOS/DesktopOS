/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Arm SMMUv3
 *   Desktop Kernel Core Component
 **********************************************************/
#include "smmu_v3.h"

#include <algorithm>
#include <arch/interrupt_controller.h>
#include <arch/pte.h>
#include <bit>
#include <cstdio>
#include <iterator>
#include <kernel/commandline.h>
#include <kernel/iommu.h>
#include <kernel/kernel.h>
#include <kernel/processor.h>

// Each translated requester's stream has a stream table entry selecting stage 1 translation with
// one context descriptor, which names the requester's page tables and an ASID of its own. The
// tables use the VMSAv8-64 format the kernel's own use, with 39-bit device addresses, so they start
// at level 1. Their granule is the kernel's 4 KB, or 16 KB for a unit without that. A stream
// nothing has named has no valid entry, and the unit aborts its accesses and records an event.
//
// Only coherent units are driven: the kernel writes tables and queues through the direct map and
// relies on the unit snooping them. A unit that is not is left as firmware left it.
namespace desktop::kernel::smmuv3 {
namespace {

// Registers. Everything is in the first 64 KB page but the event queue's indexes, in the second.
constexpr size_t kIdr0 = 0x0;
constexpr size_t kIdr1 = 0x4;
constexpr size_t kIdr5 = 0x14;
constexpr size_t kAidr = 0x1c;
constexpr size_t kCr0 = 0x20;
constexpr size_t kCr0Ack = 0x24;
constexpr size_t kCr1 = 0x28;
constexpr size_t kCr2 = 0x2c;
constexpr size_t kGbpa = 0x44;
constexpr size_t kIrqControl = 0x50;
constexpr size_t kIrqControlAck = 0x54;
constexpr size_t kGlobalError = 0x60;
constexpr size_t kGlobalErrorAck = 0x64;
constexpr size_t kStreamTableBase = 0x80;
constexpr size_t kStreamTableConfig = 0x88;
constexpr size_t kCommandQueueBase = 0x90;
constexpr size_t kCommandQueueProduce = 0x98;
constexpr size_t kCommandQueueConsume = 0x9c;
constexpr size_t kEventQueueBase = 0xa0;
constexpr size_t kEventQueueProduce = 0x100a8;
constexpr size_t kEventQueueConsume = 0x100ac;
constexpr size_t kRegisterWindow = 0x20000;

// IDR0: the translation stages, the table formats, whether the unit's own accesses are coherent,
// the stream table's levels and the optional protocols.
constexpr uint32_t kIdr0Stage2 = 1u << 0;
constexpr uint32_t kIdr0Stage1 = 1u << 1;
constexpr unsigned kIdr0TableFormatShift = 2;
constexpr uint32_t kIdr0TableFormatAarch64 = 2;
constexpr uint32_t kIdr0Coherent = 1u << 4;
constexpr uint32_t kIdr0Ats = 1u << 10;
constexpr uint32_t kIdr0Asid16 = 1u << 12;
constexpr uint32_t kIdr0Msi = 1u << 13;
constexpr uint32_t kIdr0Pri = 1u << 16;
constexpr unsigned kIdr0StreamTableShift = 27;

// IDR1: stream and substream ID widths, and the largest queues.
constexpr uint32_t kIdr1StreamBits = 0x3f;
constexpr unsigned kIdr1SubstreamShift = 6;
constexpr uint32_t kIdr1SubstreamBits = 0x1f;
constexpr unsigned kIdr1EventQueueShift = 16;
constexpr unsigned kIdr1CommandQueueShift = 21;
constexpr uint32_t kIdr1QueueSize = 0x1f;

// IDR5: output address size and translation granules.
constexpr uint32_t kIdr5OutputSize = 7;
constexpr uint32_t kIdr5Granule4K = 1u << 4;
constexpr uint32_t kIdr5Granule16K = 1u << 5;
constexpr uint32_t kIdr5Granule64K = 1u << 6;
constexpr unsigned kOutputSizes[] = {32, 36, 40, 42, 44, 48, 52};

constexpr uint32_t kCr0Enable = 1u << 0;
constexpr uint32_t kCr0EventQueue = 1u << 2;
constexpr uint32_t kCr0CommandQueue = 1u << 3;

// CR1: tables and queues are inner shareable and write-back cacheable, which a coherent unit
// snoops.
constexpr uint32_t kCr1Value = (3u << 10) | (1u << 8) | (1u << 6) | (3u << 4) | (1u << 2) | 1u;

// CR2: record events for stream IDs beyond the table, and keep the unit's TLB out of the
// processors' broadcast invalidations (PTM), since the kernel invalidates it by command.
constexpr uint32_t kCr2Value = (1u << 2) | (1u << 1);

constexpr uint32_t kGbpaAbort = 1u << 20;

constexpr uint32_t kIrqGlobalErrors = 1u << 0;
constexpr uint32_t kIrqEvents = 1u << 2;

constexpr uint32_t kGlobalErrorCommand = 1u << 0;

// The stream table's and queues' base registers: a read-allocate hint, the address, and the
// queue's size.
constexpr uint64_t kReadAllocate = uint64_t{1} << 62;
constexpr uint64_t kTableAddress = 0x000fffffffffffc0;
constexpr uint64_t kQueueAddress = 0x000fffffffffffe0;

// A two-level stream table's split: each second-level table holds the streams of one PCI bus.
constexpr unsigned kSplit = 8;
constexpr uint32_t kStreamTableTwoLevel = 1u << 16;
constexpr unsigned kStreamTableSplitShift = 6;

// Stream table entries, 64 bytes. A valid entry selecting stage 1 with one context descriptor,
// whose walks are inner shareable and write-back cacheable, taking each access's shareability from
// the device.
constexpr size_t kStreamEntryWords = 8;
constexpr uint64_t kStreamValid = 1;
constexpr uint64_t kStreamStage1 = uint64_t{5} << 1;
constexpr uint64_t kStreamWalks = (uint64_t{1} << 2) | (uint64_t{1} << 4) | (uint64_t{3} << 6);
constexpr uint64_t kStreamIncomingShareability = uint64_t{1} << 44;

// Context descriptors: 39-bit inputs, the granule, inner shareable write-back walks, no second
// table, AArch64 format, faults recorded and aborted, and an ASID private to the unit. Either
// granule takes three levels of tables to translate 39 bits.
constexpr unsigned kInputBits = 39;
constexpr uint64_t kContextTranslation = (64 - kInputBits) | (uint64_t{1} << 8) |
                                         (uint64_t{1} << 10) | (uint64_t{3} << 12) |
                                         (uint64_t{1} << 30);
constexpr uint64_t kContextGranule16K = uint64_t{2} << 6;
constexpr uint64_t kContextValid = uint64_t{1} << 31;
constexpr unsigned kContextOutputShift = 32;
constexpr uint64_t kContextAarch64 = uint64_t{1} << 41;
constexpr uint64_t kContextRecord = uint64_t{1} << 45;
constexpr uint64_t kContextAbort = uint64_t{1} << 46;
constexpr uint64_t kContextPrivateAsid = uint64_t{1} << 47;
constexpr unsigned kContextAsidShift = 48;
constexpr uint64_t kContextTableAddress = 0x000ffffffffffff0;

// Page table descriptors: a table, and the output address field both kinds share.
constexpr uint64_t kTableDescriptor = 3;
constexpr uint64_t kOutputAddress = 0x0000fffffffff000;

// Commands, 16 bytes.
constexpr uint64_t kInvalidateStream = 0x03;
constexpr uint64_t kInvalidateAllStreams = 0x04;
constexpr uint64_t kInvalidateAsid = 0x11;
constexpr uint64_t kInvalidateAllTranslations = 0x30;
constexpr uint64_t kSync = 0x46;

constexpr size_t kCommandBytes = 16;
constexpr size_t kEventBytes = 32;

// Queue sizes, as powers of two: a page each.
constexpr unsigned kCommandQueueOrder = 8;
constexpr unsigned kEventQueueOrder = 7;

// How long the kernel waits for the unit to finish its commands, and for CR0 to be acknowledged.
constexpr uint64_t kCommandTimeout = 1000000;

// How many events a unit reports a second; a device looping on a bad address faults at bus speed.
constexpr unsigned kEventLinesPerSecond = 8;

struct Command {
  uint64_t words[2];
};

// A requester as "pci00:04.0", as the Device Manager names one.
struct RequesterName {
  char text[16];
};

RequesterName name(uint32_t requester) {
  RequesterName name;
  snprintf(name.text, sizeof(name.text), "pci%02x:%02x.%x", (requester >> 8) & 0xff,
           (requester >> 3) & 0x1f, requester & 7);
  return name;
}

const char *eventName(unsigned type) {
  switch (type) {
  case 0x01:
    return "an unsupported transaction";
  case 0x02:
    return "an access from a stream beyond the table";
  case 0x03:
    return "a failed fetch of a stream entry";
  case 0x04:
    return "an access from a blocked stream";
  case 0x05:
    return "a bad ATS request";
  case 0x06:
    return "an access from a disabled stream";
  case 0x07:
    return "a forbidden translation";
  case 0x08:
    return "a bad substream";
  case 0x09:
    return "a failed fetch of a context descriptor";
  case 0x0a:
    return "a bad context descriptor";
  case 0x0b:
    return "an aborted table walk";
  case 0x10:
    return "an access to an unmapped address";
  case 0x11:
    return "an address beyond the translation";
  case 0x12:
    return "an access flag fault";
  case 0x13:
    return "a permission fault";
  case 0x20:
    return "a TLB conflict";
  case 0x21:
    return "a configuration cache conflict";
  default:
    return "an event";
  }
}

// The stage 1 entry for one page the device reads and writes. Both EL0 and EL1 may use it, since a
// device's accesses may come as either, and it is not global: every requester has its own ASID.
uint64_t leafEntry(physaddr_t frame, MemoryCache cache) {
  auto pte = Pte(Pte::Type::kPhysical, frame, MemoryPermissions::kReadWrite, cache).user(true);
  uint64_t value;
  static_assert(sizeof(pte) == sizeof(value));
  memcpy(&value, &pte, sizeof(value));
  return value;
}

void storeBarrier() { asm volatile("dsb ish" ::: "memory"); }

class Unit;

// One requester's stage 1 tables.
class Context final : public iommu::Tables {
public:
  Context(Unit &unit, uint16_t asid, unsigned pageOrder, physaddr_t root)
      : unit_(unit), asid_(asid), pageOrder_(pageOrder), root_(root) {}

  void map(uint64_t address, const physaddr_t *frames, size_t count) override {
    for (size_t i = 0; i < count; i += size_t{1} << pageOrder_) {
      *entry(address + i * kPageSize, true) = leafEntry(frames[i], MemoryCache::kWriteBack);
    }

    // A new entry needs no invalidation, since the unit caches only valid ones; it only has to be
    // in memory before the driver hands the address to its device.
    storeBarrier();
  }

  void unmap(uint64_t address, size_t count) override;

  // Enters one page outside the address allocator: the doorbell.
  void enter(uint64_t address, uint64_t value) {
    *entry(address, true) = value;
    storeBarrier();
  }

  physaddr_t root() const { return root_; }
  uint16_t asid() const { return asid_; }

private:
  // The level 3 entry for `address`, making the tables above it when `create` is set, or null if
  // one is missing and it is not. A table is one of the unit's pages. Tables are never freed: a
  // translation lasts until the machine stops.
  uint64_t *entry(uint64_t address, bool create) {
    auto pageBits = static_cast<unsigned>(std::countr_zero(kPageSize << pageOrder_));
    auto indexBits = pageBits - 3;
    auto slotIn = [&](physaddr_t table, unsigned shift) {
      return static_cast<uint64_t *>(physicalAddressToVirtual(table)) +
             ((address >> shift) & ((uint64_t{1} << indexBits) - 1));
    };

    auto table = root_;
    for (auto shift : {pageBits + 2 * indexBits, pageBits + indexBits}) {
      auto slot = slotIn(table, shift);
      if (!(*slot & 1)) {
        if (!create) {
          return nullptr;
        }

        auto next = allocatePages(pageOrder_, true);
        countKernelPages(KernelUse::kDevices, int64_t{1} << pageOrder_);

        // The new table is zeroed before the entry that leads to it can be seen.
        __atomic_store_n(slot, next | kTableDescriptor, __ATOMIC_RELEASE);
      }

      table = *slot & kOutputAddress;
    }

    return slotIn(table, pageBits);
  }

  Unit &unit_;
  const uint16_t asid_;
  const unsigned pageOrder_;
  const physaddr_t root_;
};

class Unit final : public iommu::Unit {
public:
  Unit(const boot::IommuDescription &description, size_t index)
      : description_(description.units[index]), requesterMask_(description.requesterMask) {
    for (size_t i = 0; i < description.streamCount; ++i) {
      if ((description.streams[i].unit == index) && (streamCount_ < std::size(streams_))) {
        streams_[streamCount_++] = description.streams[i];
      }
    }

    windowCount_ = std::min(description.windowCount, std::size(windows_));
    std::copy_n(description.windows, windowCount_, windows_);
  }

  // Reports the unit and, if the kernel can drive it, turns it on. False, with a line saying why,
  // if it is left as firmware left it.
  bool start();

  bool covers(uint32_t requester) const override {
    uint32_t stream;
    return streamFor(requester, stream);
  }

  size_t pageSize() const override { return kPageSize << pageOrder_; }
  size_t deviceAddresses(PhysicalRange *ranges, size_t capacity) const override;
  iommu::Tables *attach(uint32_t requester) override;

  physaddr_t registers() const override { return description_.registers.start; }
  size_t registersSize() const override { return description_.registers.size; }

  // Discards the unit's cached translations for an ASID, and waits for it to confirm.
  void invalidate(uint16_t asid) {
    Command command{{kInvalidateAsid | (uint64_t{asid} << 48), 0}};
    submit(&command, 1);
  }

private:
  uint32_t read32(size_t offset) const {
    return *reinterpret_cast<volatile const uint32_t *>(registers_ + offset);
  }

  void write32(size_t offset, uint32_t value) {
    *reinterpret_cast<volatile uint32_t *>(registers_ + offset) = value;
  }

  void write64(size_t offset, uint64_t value) {
    *reinterpret_cast<volatile uint64_t *>(registers_ + offset) = value;
  }

  // The stream a requester presents to this unit, from the PCI host's map. The virt board has one
  // host, in segment 0.
  bool streamFor(uint32_t requester, uint32_t &stream) const {
    if (requester >> 16) {
      return false;
    }

    auto rid = requester & requesterMask_;
    for (size_t i = 0; i < streamCount_; ++i) {
      const auto &map = streams_[i];
      if ((rid >= map.requesterBase) && (rid - map.requesterBase < map.count)) {
        stream = map.streamBase + (rid - map.requesterBase);
        return true;
      }
    }

    return false;
  }

  bool requesterFor(uint32_t stream, uint32_t &requester) const {
    for (size_t i = 0; i < streamCount_; ++i) {
      const auto &map = streams_[i];
      if ((stream >= map.streamBase) && (stream - map.streamBase < map.count)) {
        requester = map.requesterBase + (stream - map.streamBase);
        return true;
      }
    }

    return false;
  }

  bool setControl(uint32_t value);
  void describe(uint32_t idr0, uint32_t idr1, uint32_t idr5, uint32_t aidr, uint32_t cr0,
                uint32_t gbpa) const;
  uint64_t *streamEntry(uint32_t stream);
  void submit(const Command *commands, size_t count);

  static bool isr(void *context);
  static void deferred(void *context);
  void drain();
  void report(const volatile uint64_t *event);
  bool takeLine();

  const boot::SmmuDescription description_;
  const uint32_t requesterMask_;
  boot::SmmuStreams streams_[boot::IommuDescription::kMaxStreams];
  size_t streamCount_ = 0;
  boot::MemoryRange windows_[boot::IommuDescription::kMaxWindows];
  size_t windowCount_ = 0;

  volatile uint8_t *registers_ = nullptr;
  physaddr_t doorbell_ = 0;

  // The unit's page, in the processor's: 4 KB, or 16 KB from a unit without those.
  unsigned pageOrder_ = 0;
  unsigned outputSize_ = 0;
  uint32_t asidLimit_ = 0;
  uint32_t nextAsid_ = 1;

  // The stream table: linear, or a first level whose second-level tables are made per bus as its
  // first requester is attached. Edited only by attach, which the translations' lock serializes.
  bool twoLevel_ = false;
  unsigned streamBits_ = 0;
  physaddr_t streamTable_ = 0;

  // The command queue, consumed before submit() returns, so it is empty between calls.
  uint8_t *commands_ = nullptr;
  uint32_t commandProduce_ = 0;
  Spinlock commandLock_{"smmu commands"};

  uint8_t *events_ = nullptr;
  uint32_t eventConsume_ = 0;
  uint32_t eventOverflow_ = 0;
  uint64_t windowStart_ = 0;
  unsigned linesInWindow_ = 0;
  uint64_t notShown_ = 0;
  Dpc dpc_{deferred, this};
  Spinlock eventLock_{"smmu events"};
};

void Context::unmap(uint64_t address, size_t count) {
  for (size_t i = 0; i < count; i += size_t{1} << pageOrder_) {
    if (auto slot = entry(address + i * kPageSize, false)) {
      *slot = 0;
    }
  }

  storeBarrier();
  unit_.invalidate(asid_);
}

bool Unit::setControl(uint32_t value) {
  write32(kCr0, value);
  auto start = getMonotonicTicks();
  while (read32(kCr0Ack) != value) {
    if (getMonotonicTicks() - start > kCommandTimeout) {
      return false;
    }

    cpuRelax();
  }

  return true;
}

void Unit::submit(const Command *commands, size_t count) {
  constexpr uint32_t kEntries = 1u << kCommandQueueOrder;
  constexpr uint32_t kPointer = (kEntries << 1) - 1;
  assert(count < kEntries);

  Spinlock::Region lock(commandLock_);
  auto put = [&](const Command &command) {
    memcpy(commands_ + (commandProduce_ & (kEntries - 1)) * kCommandBytes, &command,
           sizeof(command));
    commandProduce_ = (commandProduce_ + 1) & kPointer;
  };

  for (size_t i = 0; i < count; ++i) {
    put(commands[i]);
  }

  // The unit consumes a sync only once every command before it has completed, which for an
  // invalidation means the unit no longer uses what it invalidated.
  put(Command{{kSync, 0}});
  storeBarrier();
  write32(kCommandQueueProduce, commandProduce_);

  auto start = getMonotonicTicks();
  for (;;) {
    auto consume = read32(kCommandQueueConsume);
    if ((consume & kPointer) == commandProduce_) {
      return;
    }

    // Every command is the kernel's own, so one the unit refuses is a kernel bug, and memory must
    // not be freed while the unit might still use it.
    if ((read32(kGlobalError) ^ read32(kGlobalErrorAck)) & kGlobalErrorCommand) {
      printf("SMMUv3: the unit refused a command, error %u.\n", (consume >> 24) & 0x7f);
      panic("The SMMU refused a command the kernel issued");
    }

    if (getMonotonicTicks() - start > kCommandTimeout) {
      panic("The SMMU did not complete the kernel's commands");
    }

    cpuRelax();
  }
}

void Unit::describe(uint32_t idr0, uint32_t idr1, uint32_t idr5, uint32_t aidr, uint32_t cr0,
                    uint32_t gbpa) const {
  printf("SMMUv3: unit at %llx, %llu KB of registers%s\n",
         static_cast<unsigned long long>(description_.registers.start),
         static_cast<unsigned long long>(description_.registers.size / 1024),
         description_.coherent ? ", coherent" : ", not coherent");

  auto outputSize = idr5 & kIdr5OutputSize;
  printf("SMMUv3:   version 3.%u; stage 1 %s, stage 2 %s; %s stream table; %u-bit streams, "
         "%u-bit substreams, %u-bit output addresses\n",
         aidr & 0xf, (idr0 & kIdr0Stage1) ? "yes" : "no", (idr0 & kIdr0Stage2) ? "yes" : "no",
         ((idr0 >> kIdr0StreamTableShift) & 3) ? "two-level" : "linear", idr1 & kIdr1StreamBits,
         (idr1 >> kIdr1SubstreamShift) & kIdr1SubstreamBits,
         outputSize < std::size(kOutputSizes) ? kOutputSizes[outputSize] : 0);
  printf("SMMUv3:   granules%s%s%s; coherent walks %s, 16-bit ASIDs %s, message interrupts %s, "
         "ATS %s, PRI %s (IDR0 %08x)\n",
         (idr5 & kIdr5Granule4K) ? " 4K" : "", (idr5 & kIdr5Granule16K) ? " 16K" : "",
         (idr5 & kIdr5Granule64K) ? " 64K" : "", (idr0 & kIdr0Coherent) ? "yes" : "no",
         (idr0 & kIdr0Asid16) ? "yes" : "no", (idr0 & kIdr0Msi) ? "yes" : "no",
         (idr0 & kIdr0Ats) ? "yes" : "no", (idr0 & kIdr0Pri) ? "yes" : "no", idr0);
  printf("SMMUv3:   %s at the hand-off: CR0 %08x, GBPA %08x (%s while off)\n",
         (cr0 & kCr0Enable) ? "translating" : "off", cr0, gbpa,
         (gbpa & kGbpaAbort) ? "aborting" : "bypassing");

  if (description_.combinedInterrupt) {
    printf("SMMUv3:   one interrupt for everything, %u\n", description_.combinedInterrupt);
  } else {
    printf("SMMUv3:   interrupts: events %u, PRI %u, command sync %u, global errors %u (0 is "
           "none)\n",
           description_.eventInterrupt, description_.priInterrupt, description_.syncInterrupt,
           description_.errorInterrupt);
  }

  for (size_t i = 0; i < streamCount_; ++i) {
    const auto &map = streams_[i];
    printf("SMMUv3:   requesters %s-%s, masked with %x, as streams %x-%x\n",
           name(map.requesterBase).text, name(map.requesterBase + map.count - 1).text,
           requesterMask_, map.streamBase, map.streamBase + map.count - 1);
  }
}

bool Unit::start() {
  if ((description_.registers.start % kPageSize) ||
      (description_.registers.size < kRegisterWindow)) {
    printf("SMMUv3: unit at %llx has registers the kernel cannot use.\n",
           static_cast<unsigned long long>(description_.registers.start));
    return false;
  }

  registers_ = static_cast<volatile uint8_t *>(
      mapIoSpace(description_.registers.start, kRegisterWindow, MemoryPermissions::kReadWrite,
                 MemoryCache::kStrongUncacheable));

  auto idr0 = read32(kIdr0);
  auto idr1 = read32(kIdr1);
  auto idr5 = read32(kIdr5);
  describe(idr0, idr1, idr5, read32(kAidr), read32(kCr0), read32(kGbpa));

  // The streams this unit's requesters present, which decides how large a table it needs.
  uint64_t streamEnd = 0;
  for (size_t i = 0; i < streamCount_; ++i) {
    streamEnd = std::max(streamEnd, uint64_t{streams_[i].streamBase} + streams_[i].count);
  }

  while ((uint64_t{1} << streamBits_) < streamEnd) {
    ++streamBits_;
  }

  auto eventInterrupt =
      description_.combinedInterrupt ? description_.combinedInterrupt : description_.eventInterrupt;
  auto errorInterrupt =
      description_.combinedInterrupt ? description_.combinedInterrupt : description_.errorInterrupt;
  twoLevel_ = (streamBits_ > kSplit) && ((idr0 >> kIdr0StreamTableShift) & 3);

  const char *refusal = nullptr;
  if (!commandLineNumber("iommu", 1)) {
    refusal = "iommu=0 asks for that";
  } else if (!(idr0 & kIdr0Stage1) ||
             !(((idr0 >> kIdr0TableFormatShift) & 3) & kIdr0TableFormatAarch64)) {
    refusal = "it has no stage 1 with AArch64 tables";
  } else if (!(idr5 & (kIdr5Granule4K | kIdr5Granule16K))) {
    refusal = "it has no 4 KB or 16 KB granule";
  } else if (!(idr0 & kIdr0Coherent) || !description_.coherent) {
    refusal = "it is not coherent";
  } else if (!streamCount_) {
    refusal = "no requester presents a stream to it";
  } else if (streamBits_ > (idr1 & kIdr1StreamBits)) {
    refusal = "its streams are narrower than the requesters' map";
  } else if (!twoLevel_ && (streamBits_ > kSplit + 2)) {
    refusal = "its streams need a two-level table it does not have";
  } else if (!eventInterrupt || !errorInterrupt) {
    refusal = "it names no wired interrupts";
  } else if ((((idr1 >> kIdr1CommandQueueShift) & kIdr1QueueSize) < kCommandQueueOrder) ||
             (((idr1 >> kIdr1EventQueueShift) & kIdr1QueueSize) < kEventQueueOrder)) {
    refusal = "its queues are too small";
  }

  if (refusal) {
    printf("SMMUv3:   left as firmware left it: %s.\n", refusal);
    return false;
  }

  pageOrder_ = (idr5 & kIdr5Granule4K) ? 0 : 2;
  outputSize_ = idr5 & kIdr5OutputSize;
  asidLimit_ = (idr0 & kIdr0Asid16) ? 0x10000 : 0x100;
  doorbell_ = messageInterruptDoorbell();

  if ((read32(kCr0) & kCr0Enable) && !setControl(0)) {
    printf("SMMUv3:   left as firmware left it: it did not turn off.\n");
    return false;
  }

  // The stream table: a first level of one descriptor per bus, or for few streams one table of
  // entries. Every entry starts invalid, which blocks its stream.
  auto tableBytes =
      twoLevel_ ? (size_t{8} << (streamBits_ - kSplit)) : (kStreamEntryWords * 8 << streamBits_);
  unsigned tableOrder = 0;
  while ((kPageSize << tableOrder) < tableBytes) {
    ++tableOrder;
  }

  streamTable_ = allocatePages(tableOrder, true);
  auto commandQueue = allocatePage(true);
  auto eventQueue = allocatePage(true);
  countKernelPages(KernelUse::kDevices, (int64_t{1} << tableOrder) + 2);
  commands_ = static_cast<uint8_t *>(physicalAddressToVirtual(commandQueue));
  events_ = static_cast<uint8_t *>(physicalAddressToVirtual(eventQueue));

  write32(kCr1, kCr1Value);
  write32(kCr2, kCr2Value);
  write64(kStreamTableBase, kReadAllocate | (streamTable_ & kTableAddress));
  write32(kStreamTableConfig,
          (twoLevel_ ? (kStreamTableTwoLevel | (kSplit << kStreamTableSplitShift)) : 0) |
              streamBits_);
  write64(kCommandQueueBase, kReadAllocate | (commandQueue & kQueueAddress) | kCommandQueueOrder);
  write32(kCommandQueueProduce, 0);
  write32(kCommandQueueConsume, 0);
  write64(kEventQueueBase, kReadAllocate | (eventQueue & kQueueAddress) | kEventQueueOrder);
  write32(kEventQueueProduce, 0);
  write32(kEventQueueConsume, 0);
  storeBarrier();

  if (!setControl(kCr0CommandQueue)) {
    printf("SMMUv3:   left off: its command queue did not start.\n");
    return false;
  }

  // Whatever the unit cached under firmware is stale.
  Command invalidations[] = {{{kInvalidateAllStreams, 31}}, {{kInvalidateAllTranslations, 0}}};
  submit(invalidations, std::size(invalidations));

  if (!setControl(kCr0CommandQueue | kCr0EventQueue)) {
    printf("SMMUv3:   left off: its event queue did not start.\n");
    return false;
  }

  // Edge-triggered, as the binding's wired interrupts are; each queues the one DPC that drains
  // the event queue and the global errors.
  installInterruptHandler(static_cast<int>(eventInterrupt), isr, this);
  configureInterrupt(static_cast<int>(eventInterrupt), false, false, Irql::kDevice);
  if (errorInterrupt != eventInterrupt) {
    installInterruptHandler(static_cast<int>(errorInterrupt), isr, this);
    configureInterrupt(static_cast<int>(errorInterrupt), false, false, Irql::kDevice);
  }

  write32(kIrqControl, kIrqGlobalErrors | kIrqEvents);
  auto start = getMonotonicTicks();
  while ((read32(kIrqControlAck) != (kIrqGlobalErrors | kIrqEvents)) &&
         (getMonotonicTicks() - start < kCommandTimeout)) {
    cpuRelax();
  }

  if (!setControl(kCr0CommandQueue | kCr0EventQueue | kCr0Enable)) {
    printf("SMMUv3:   left off: it did not turn on.\n");
    return false;
  }

  printf("SMMUv3:   translating; every requester is blocked until a device is created for it%s.\n",
         doorbell_ ? "" : ", and no message interrupts can reach the processors");
  return true;
}

uint64_t *Unit::streamEntry(uint32_t stream) {
  if (!twoLevel_) {
    return static_cast<uint64_t *>(physicalAddressToVirtual(streamTable_)) +
           size_t{stream} * kStreamEntryWords;
  }

  // A bus's 256 entries, 16 KB, made when its first requester is attached. Its descriptor gives
  // the table's address and its span, the split plus one.
  auto descriptor =
      static_cast<uint64_t *>(physicalAddressToVirtual(streamTable_)) + (stream >> kSplit);
  if (!(*descriptor & 0x1f)) {
    auto table = allocatePages(2, true);
    countKernelPages(KernelUse::kDevices, 4);
    __atomic_store_n(descriptor, (table & kTableAddress) | (kSplit + 1), __ATOMIC_RELEASE);
  }

  return static_cast<uint64_t *>(physicalAddressToVirtual(*descriptor & kTableAddress)) +
         size_t{stream & ((1u << kSplit) - 1)} * kStreamEntryWords;
}

// RAM's own, or where RAM lies past what the tables translate, as a Mac's does, every address they
// translate but the PCI windows' and the doorbell's.
size_t Unit::deviceAddresses(PhysicalRange *ranges, size_t capacity) const {
  constexpr auto kEnd = uint64_t{1} << kInputBits;
  auto count = iommu::Unit::deviceAddresses(ranges, capacity);
  if (std::all_of(ranges, ranges + std::min(count, capacity),
                  [](const PhysicalRange &range) { return range.start + range.size <= kEnd; })) {
    return count;
  }

  boot::MemoryRange taken[boot::IommuDescription::kMaxWindows + 1];
  auto takenEnd = std::copy_n(windows_, windowCount_, taken);
  *takenEnd++ = {alignDown(doorbell_, pageSize()), pageSize()};
  std::sort(taken, takenEnd, [](const boot::MemoryRange &a, const boot::MemoryRange &b) {
    return a.start < b.start;
  });

  count = 0;
  uint64_t at = 0;
  auto add = [&](uint64_t end) {
    if ((end > at) && (count < capacity)) {
      ranges[count++] = {at, end - at};
    }
  };
  for (auto range = taken; range != takenEnd; ++range) {
    add(std::min(range->start, kEnd));
    at = std::max(at, range->start + range->size);
  }
  add(kEnd);
  return count;
}

iommu::Tables *Unit::attach(uint32_t requester) {
  uint32_t stream = 0;
  if (!streamFor(requester, stream) || (nextAsid_ >= asidLimit_)) {
    throw OutOfMemoryException();
  }

  // Everything that can fail comes before the stream's entry is written. A failure partway leaves
  // a page or two allocated, which only an allocation failure at boot could cause.
  auto root = allocatePages(pageOrder_, true);
  auto descriptorPage = allocatePage(true);
  countKernelPages(KernelUse::kDevices, (1u << pageOrder_) + 1);
  auto context = new Context(*this, static_cast<uint16_t>(nextAsid_++), pageOrder_, root);

  // The doorbell at its own address, which lies outside every range deviceAddresses gives and so
  // outside every allocation, so that the device's message interrupts arrive.
  if (doorbell_) {
    context->enter(doorbell_,
                   leafEntry(alignDown(doorbell_, pageSize()), MemoryCache::kStrongUncacheable));
  }

  auto entry = streamEntry(stream);

  // The context descriptor, valid last.
  auto descriptor = static_cast<uint64_t *>(physicalAddressToVirtual(descriptorPage));
  descriptor[1] = root & kContextTableAddress;
  descriptor[3] = kMairValue;
  storeBarrier();
  descriptor[0] = kContextTranslation | (pageOrder_ ? kContextGranule16K : 0) | kContextValid |
                  (uint64_t{outputSize_} << kContextOutputShift) | kContextAarch64 |
                  kContextRecord | kContextAbort | kContextPrivateAsid |
                  (uint64_t{context->asid()} << kContextAsidShift);

  // Then the stream's entry, valid last, and the unit told to read it again.
  entry[1] = kStreamWalks | kStreamIncomingShareability;
  storeBarrier();
  entry[0] = kStreamValid | kStreamStage1 | (descriptorPage & kTableAddress);
  storeBarrier();

  Command invalidate{{kInvalidateStream | (uint64_t{stream} << 32), 0}};
  submit(&invalidate, 1);
  return context;
}

bool Unit::isr(void *context) {
  static_cast<Unit *>(context)->dpc_.queue();
  return true;
}

void Unit::deferred(void *context) { static_cast<Unit *>(context)->drain(); }

bool Unit::takeLine() {
  auto now = getMonotonicTicks();
  if (now - windowStart_ >= 1000000) {
    if (notShown_) {
      printf("SMMUv3: %llu more events were not shown.\n",
             static_cast<unsigned long long>(notShown_));
    }

    windowStart_ = now;
    linesInWindow_ = 0;
    notShown_ = 0;
  }

  if (linesInWindow_ < kEventLinesPerSecond) {
    ++linesInWindow_;
    return true;
  }

  ++notShown_;
  return false;
}

void Unit::report(const volatile uint64_t *event) {
  auto type = static_cast<unsigned>(event[0] & 0xff);
  auto stream = static_cast<uint32_t>(event[0] >> 32);

  uint32_t requester = 0;
  auto known = requesterFor(stream, requester);
  if (known) {
    if (auto translation = iommu::existingTranslation(requester)) {
      translation->countFault();
    }
  }

  if (!takeLine()) {
    return;
  }

  char from[24];
  if (known) {
    snprintf(from, sizeof(from), "%s", name(requester).text);
  } else {
    snprintf(from, sizeof(from), "stream %x", stream);
  }

  // The translation faults carry the address and whether the access read or wrote.
  if ((type >= 0x10) && (type <= 0x13)) {
    printf("SMMUv3: %s by %s, %s device address %llx.\n", eventName(type), from,
           ((event[1] >> 35) & 1) ? "reading" : "writing",
           static_cast<unsigned long long>(event[2]));
  } else {
    printf("SMMUv3: %s by %s.\n", eventName(type), from);
  }
}

void Unit::drain() {
  constexpr uint32_t kEntries = 1u << kEventQueueOrder;
  constexpr uint32_t kPointer = (kEntries << 1) - 1;
  constexpr uint32_t kOverflow = 1u << 31;

  Spinlock::Region lock(eventLock_);

  // Errors in the unit itself, acknowledged by making the acknowledgement register's bits match.
  // A refused command is left to submit(), which is waiting for it.
  auto errors = read32(kGlobalError);
  auto acknowledged = read32(kGlobalErrorAck);
  auto active = (errors ^ acknowledged) & ~kGlobalErrorCommand;
  if (active) {
    printf("SMMUv3: global errors %x.\n", active);
    write32(kGlobalErrorAck, acknowledged ^ active);
  }

  auto produce = read32(kEventQueueProduce);
  asm volatile("dsb ld" ::: "memory");

  auto consume = eventConsume_;
  while ((consume & kPointer) != (produce & kPointer)) {
    report(reinterpret_cast<const volatile uint64_t *>(events_ +
                                                       (consume & (kEntries - 1)) * kEventBytes));
    consume = (consume + 1) & kPointer;
  }

  if ((produce ^ eventOverflow_) & kOverflow) {
    printf("SMMUv3: the event queue overflowed; events were lost.\n");
    eventOverflow_ = produce & kOverflow;
  }

  eventConsume_ = consume;
  write32(kEventQueueConsume, consume | eventOverflow_);
}
} // namespace

void start(const boot::IommuDescription &description) {
  for (size_t i = 0; i < description.unitCount; ++i) {
    auto unit = new Unit(description, i);
    if (unit->start()) {
      iommu::addUnit(*unit);
    }
  }
}
} // namespace desktop::kernel::smmuv3

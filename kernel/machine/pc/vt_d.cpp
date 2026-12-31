/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel I/O virtualization
 *   Desktop Kernel Core Component
 **********************************************************/
#include "vt_d.h"

#include <algorithm>
#include <arch/apic.h>
#include <atomic>
#include <bit>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <kernel/commandline.h>
#include <kernel/debug.h>
#include <kernel/iommu.h>
#include <kernel/kernel.h>
#include <kernel/memory.h>
#include <kernel/processor.h>
#include <machine/firmware_tables.h>
#include <vector>

// Each unit runs in legacy mode: a root table leads to a context table for each bus, and those to
// each requester's own page tables, under a domain ID of its own. An entry that is not present
// blocks its requester, so a unit starts with every one absent and gains those devices are created
// for. A requester's address translation service stays refused, and a device firmware says needs an
// address translation cache has it run by the hardware in this mode, as Linux relies on
// (dmar_ats_supported in drivers/iommu/intel/iommu.c). See kernel/iommu.md.
//
// A unit that remaps interrupts has one table for all of them, each entry naming the requester that
// may raise it, and refuses every message that does not name an entry. That includes the I/O
// APICs', so their lines have entries too.
//
// Units need not snoop the processors' caches when they read their tables (the extended capability
// register's C bit, which the Dell XPS 13 DX13260's units leave clear), so every store to one goes
// through Unit::publish. The invalidation queue and what its waits store are always coherent.
namespace desktop::kernel::vtd {
namespace {
using namespace boot::firmware;

// Registers.
constexpr size_t kVersion = 0x00;
constexpr size_t kCapabilities = 0x08;
constexpr size_t kExtendedCapabilities = 0x10;
constexpr size_t kGlobalCommand = 0x18;
constexpr size_t kGlobalStatus = 0x1c;
constexpr size_t kRootTable = 0x20;
constexpr size_t kFaultStatus = 0x34;
constexpr size_t kFaultControl = 0x38;
constexpr size_t kFaultData = 0x3c;
constexpr size_t kFaultAddress = 0x40;
constexpr size_t kFaultAddressHigh = 0x44;
constexpr size_t kProtectedMemory = 0x64;
constexpr size_t kQueueHead = 0x80;
constexpr size_t kQueueTail = 0x88;
constexpr size_t kQueueBase = 0x90;
constexpr size_t kInterruptTable = 0xb8;

// The global command register's bits, which the status register reports at the same places. The
// commands that act once, whose status bits are left out of what the next command writes back:
// setting the root and interrupt tables, the fault log and flushing the write buffer.
constexpr uint32_t kTranslation = 1u << 31;
constexpr uint32_t kSetRootTable = 1u << 30;
constexpr uint32_t kQueue = 1u << 26;
constexpr uint32_t kRemapping = 1u << 25;
constexpr uint32_t kSetInterruptTable = 1u << 24;
constexpr uint32_t kUnremappedAllowed = 1u << 23;
constexpr uint32_t kOnce = (1u << 30) | (1u << 29) | (1u << 27) | (1u << 24);

// The fault status register: faults lost for want of a record, and the invalidation queue's
// errors, a descriptor the unit refused and a device that did not answer. Each is cleared by
// writing it as one.
constexpr uint32_t kFaultOverflow = 1u << 0;
constexpr uint32_t kQueueError = 1u << 4;
constexpr uint32_t kQueueTimeout = 1u << 6;

// The fault control register's mask for the fault interrupt.
constexpr uint32_t kFaultMasked = 1u << 31;

// Fault recording registers, 16 bytes each: the address, then the requester, and in the last word
// the reason, whether the access read, and whether the record is in use, cleared by writing it.
constexpr size_t kFaultRecordBytes = 16;
constexpr uint32_t kFaultRecorded = 1u << 31;
constexpr uint32_t kFaultRead = 1u << 30;

// Reasons for refusing an access. Those from kInterruptReasons are for an interrupt.
constexpr unsigned kNoRootEntry = 0x01;
constexpr unsigned kNoContextEntry = 0x02;
constexpr unsigned kBeyondWidth = 0x04;
constexpr unsigned kNoWrite = 0x05;
constexpr unsigned kNoRead = 0x06;
constexpr unsigned kInterruptReasons = 0x20;
constexpr unsigned kInterruptReasonsEnd = 0x28;

// The protected memory enable register: firmware's own barrier against devices, and whether it is
// still up.
constexpr uint32_t kProtectionEnabled = 1u << 31;
constexpr uint32_t kProtectionStatus = 1u << 0;

// Invalidation descriptors, by their type in the low four bits, with how much they cover in bits
// 4-5. The waits store a word once everything before them has completed.
constexpr uint64_t kInvalidateContexts = 0x1;
constexpr uint64_t kInvalidatePages = 0x2;
constexpr uint64_t kInvalidateInterrupts = 0x4;
constexpr uint64_t kWait = 0x5;
constexpr uint64_t kEverything = uint64_t{1} << 4;
constexpr uint64_t kOneDomain = uint64_t{2} << 4;
constexpr uint64_t kOneDevice = uint64_t{3} << 4;
constexpr uint64_t kSomePages = uint64_t{3} << 4;
constexpr uint64_t kDrainWrites = uint64_t{1} << 6;
constexpr uint64_t kDrainReads = uint64_t{1} << 7;
constexpr uint64_t kWaitStore = uint64_t{1} << 5;
constexpr uint64_t kOneInterrupt = uint64_t{1} << 4;
constexpr unsigned kDescriptorInterruptShift = 32;
constexpr unsigned kDescriptorDomainShift = 16;
constexpr unsigned kDescriptorSourceShift = 32;
constexpr unsigned kWaitDataShift = 32;

// The queue: a page of descriptors, 16 bytes each, or 32 where the unit offers scalable mode, as
// Linux has them there whatever mode it runs. The base register says which.
constexpr size_t kQueueBytes = kPageSize;
constexpr uint64_t kWideDescriptors = uint64_t{1} << 11;

// Root and context tables, a page each of 16-byte entries: the table a root entry leads to, or the
// page tables a context entry does, with the domain and the tables' depth in its second word. A
// context entry's bit 1 has the unit report none of the requester's faults, present or not.
constexpr size_t kEntryWords = 2;
constexpr uint64_t kPresent = 1;
constexpr uint64_t kFaultsSilenced = 1u << 1;
constexpr uint64_t kAddressMask = 0x000ffffffffff000;
constexpr unsigned kContextDomainShift = 8;

// Page table entries: whether the device may read and write, whether the entry maps a large page
// rather than leading to a table, and snooping forced whatever the device asked, which only some
// units offer.
constexpr uint64_t kRead = 1u << 0;
constexpr uint64_t kWrite = 1u << 1;
constexpr uint64_t kLarge = 1u << 7;
constexpr uint64_t kForceSnoop = 1u << 11;
constexpr size_t kTableEntries = kPageSize / sizeof(uint64_t);
constexpr size_t kLargePages = kTableEntries;
constexpr uint64_t kLargeSize = kLargePages * kPageSize;

// The interrupt remapping table: a page of 16-byte entries, more than there are interrupt lines
// (<arch/apic.h>), its size given to the unit as a power of two less one, beside whether the
// entries' destinations are x2APIC IDs.
constexpr unsigned kInterruptEntries = kPageSize / (kEntryWords * sizeof(uint64_t));
constexpr uint64_t kInterruptTableSize = std::bit_width(kInterruptEntries) - 2;
constexpr uint64_t kExtendedDestinations = uint64_t{1} << 11;
static_assert(kInterruptLineCount <= kInterruptEntries);

// An entry's first word: present, logical destination mode, level triggered, the delivery mode in
// bits 5-7, the vector in 16-23, and the destination in the upper half, eight bits of it from bit
// 40 unless destinations are extended. Its second word: the requester that may raise it, and that
// all sixteen bits of it must match.
constexpr uint64_t kInterruptLogical = 1u << 2;
constexpr uint64_t kInterruptLevelTriggered = 1u << 4;
constexpr unsigned kInterruptModeShift = 5;
constexpr unsigned kInterruptVectorShift = 16;
constexpr unsigned kInterruptDestinationShift = 32;
constexpr uint64_t kVerifyRequester = uint64_t{1} << 18;

// The interrupt window as a message names it: 0xFEExxxxx, the destination APIC ID in bits 12-19
// and logical destination mode in bit 2; and its data, the vector in bits 0-7 and the delivery mode
// in bits 8-10. A remapped message has bit 4 of the address set, the entry's index in bits 5-19 and
// its last bit in bit 2, and data of zero.
constexpr uint64_t kInterruptWindow = 0xfee00000;
constexpr unsigned kMessageDestinationShift = 12;
constexpr uint64_t kMessageLogical = 1u << 2;
constexpr unsigned kMessageModeShift = 8;
constexpr uint32_t kModeFixed = 0;
constexpr uint32_t kModeArbitrated = 1;
constexpr uint64_t kMessageRemapped = 1u << 4;
constexpr unsigned kMessageIndexShift = 5;
constexpr unsigned kMessageIndexLastShift = 2;

// How long the kernel waits for a unit, in microseconds.
constexpr uint64_t kTimeout = 1000000;

// How many faults a unit reports a second, and how many running a requester makes in one before
// the unit is told to report no more of its: a device looping on a bad address faults at bus speed.
constexpr unsigned kFaultLinesPerSecond = 8;
constexpr unsigned kFaultsTolerated = 1000;

// Configuration space: the base class, and a bridge's secondary and subordinate buses.
constexpr size_t kPciBaseClass = 0x0b;
constexpr uint8_t kClassDisplay = 0x03;
constexpr size_t kPciSecondaryBus = 0x19;
constexpr size_t kPciSubordinateBus = 0x1a;

// A field of a capability register.
constexpr unsigned field(uint64_t value, unsigned high, unsigned low) {
  return static_cast<unsigned>((value >> low) & ((uint64_t{1} << (high - low + 1)) - 1));
}

// What a unit's two capability registers say, of what the kernel uses.
struct Abilities {
  explicit Abilities(uint64_t capabilities, uint64_t extended)
      : domains(1u << (4 + 2 * field(capabilities, 2, 0))),
        flushesWriteBuffer(field(capabilities, 4, 4)),
        protectsMemory(field(capabilities, 6, 5) != 0),
        cachesAbsentEntries(field(capabilities, 7, 7)), threeLevels(field(capabilities, 9, 9)),
        fourLevels(field(capabilities, 10, 10)), addressBits(field(capabilities, 21, 16) + 1),
        faultRecords(field(capabilities, 33, 24) * kFaultRecordBytes),
        largePages(field(capabilities, 34, 34)), somePages(field(capabilities, 39, 39)),
        faultRecordCount(field(capabilities, 47, 40) + 1),
        mostPagesOrder(field(capabilities, 53, 48)), drainsWrites(field(capabilities, 54, 54)),
        drainsReads(field(capabilities, 55, 55)), coherent(field(extended, 0, 0)),
        queue(field(extended, 1, 1)), remapsInterrupts(field(extended, 3, 3)),
        extendedDestinations(field(extended, 4, 4)), forcesSnoop(field(extended, 7, 7)),
        scalable(field(extended, 43, 43)) {}

  unsigned domains;
  bool flushesWriteBuffer;
  bool protectsMemory;
  bool cachesAbsentEntries;
  bool threeLevels;
  bool fourLevels;
  unsigned addressBits;
  size_t faultRecords;
  bool largePages;
  bool somePages;
  unsigned faultRecordCount;
  unsigned mostPagesOrder;
  bool drainsWrites;
  bool drainsReads;
  bool coherent;
  bool queue;
  bool remapsInterrupts;
  bool extendedDestinations;
  bool forcesSnoop;
  bool scalable;
};

// A run of requesters a DMAR scope names, in DeviceDescription's encoding.
struct Requesters {
  uint32_t first;
  uint32_t last;

  bool contain(uint32_t requester) const { return (requester >= first) && (requester <= last); }
};

// A requester as "00:1e.7" in a DMAR report, and as "pci00:04.0", as the Device Manager names one.
struct RequesterName {
  char text[16];
};

RequesterName name(uint32_t requester, const char *prefix = "") {
  RequesterName name;
  snprintf(name.text, sizeof(name.text), "%s%02x:%02x.%x", prefix, (requester >> 8) & 0xff,
           (requester >> 3) & 0x1f, requester & 7);
  return name;
}

// A byte of a function's configuration space, or `absent` where MCFG maps none of it.
uint8_t readConfiguration(uint32_t requester, size_t offset, uint8_t absent) {
  physaddr_t address = 0;
  if (!configurationAddress(static_cast<uint16_t>(requester >> 16),
                            static_cast<uint8_t>(requester >> 8), (requester >> 3) & 0x1f,
                            requester & 7, address)) {
    return absent;
  }

  auto space = static_cast<const volatile uint8_t *>(
      mapIoSpace(address, kPageSize, MemoryPermissions::kRead, MemoryCache::kStrongUncacheable));
  auto value = space[offset];
  unmapIoSpace(const_cast<uint8_t *>(space));
  return value;
}

// The function a scope's path ends at, following the bridges on the way by the buses firmware gave
// them. False for a path through a bridge with no bus behind it.
bool resolve(uint16_t segment, const DmarScope &scope, uint32_t &requester) {
  auto at = [&](unsigned bus, unsigned hop) {
    return (uint32_t{segment} << 16) | (bus << 8) | ((scope.path[hop * 2] & 0x1fu) << 3) |
           (scope.path[hop * 2 + 1] & 7u);
  };

  unsigned bus = scope.bus;
  for (unsigned hop = 0; hop + 1u < scope.hops; ++hop) {
    bus = readConfiguration(at(bus, hop), kPciSecondaryBus, 0);
    if (!bus || (bus == 0xff)) {
      return false;
    }
  }

  requester = at(bus, scope.hops - 1u);
  return true;
}

// Adds the requesters a scope stands for to `into`: a function, or a bridge and everything below
// it. An I/O APIC or HPET adds the one it presents.
void addRequesters(uint16_t segment, const DmarScope &scope, std::vector<Requesters> &into) {
  uint32_t requester = 0;
  if (!resolve(segment, scope, requester)) {
    printf("VT-d:   a device it names is behind a bridge with no bus, and is not told apart.\n");
    return;
  }

  into.push_back({requester, requester});
  if (scope.kind == DmarScope::Kind::kBridge) {
    uint32_t secondary = readConfiguration(requester, kPciSecondaryBus, 0);
    uint32_t subordinate = readConfiguration(requester, kPciSubordinateBus, 0);
    if (secondary && (subordinate >= secondary) && (subordinate != 0xff)) {
      auto base = uint32_t{segment} << 16;
      into.push_back({base | (secondary << 8), base | (subordinate << 8) | 0xff});
    }
  }
}

// What the unit refused, by its fault reason.
const char *reasonText(unsigned reason) {
  switch (reason) {
  case kNoRootEntry:
  case kNoContextEntry:
    return "an access by a function no device was created for";
  case kBeyondWidth:
    return "an access beyond the addresses it translates";
  case kNoWrite:
  case kNoRead:
    return "an access to an unmapped address";
  default:
    return "an access its tables do not allow";
  }
}

void storeBarrier() { asm volatile("sfence" ::: "memory"); }

uint64_t *tableAt(physaddr_t table) {
  return static_cast<uint64_t *>(physicalAddressToVirtual(table));
}

class Unit;

// One translated requester's page tables, under a domain ID of its own, and its entries in its
// unit's interrupt table.
class Domain final : public iommu::Tables {
public:
  Domain(Unit &unit, uint32_t requester, uint16_t id, physaddr_t root)
      : unit_(unit), requester_(requester), id_(id), root_(root) {}

  void map(uint64_t address, const physaddr_t *frames, size_t count) override;
  void unmap(uint64_t address, size_t count) override;

  bool remapsInterrupts() const override;
  unsigned enterInterrupt(uint64_t &address, uint32_t &data) override;
  void removeInterrupt(unsigned entry) override;

private:
  // The entry for `address` at `level`, 1 for the last, making the tables above it when `create` is
  // set, or null if one is missing and it is not. Tables are freed only when a large page takes
  // one's place: a translation lasts until the machine stops.
  uint64_t *entry(uint64_t address, unsigned level, bool create);

  // Whether a large page can map the first of the `count` frames at `frames`, at `address`.
  bool fitsLarge(uint64_t address, const physaddr_t *frames, size_t count) const;

  Unit &unit_;
  const uint32_t requester_;
  const uint16_t id_;
  const physaddr_t root_;
};

// The entries of one I/O APIC's lines in its unit's interrupt table.
class IoApicEntries final : public IoApicRemapper {
public:
  IoApicEntries(Unit &unit, uint32_t requester) : unit_(unit), requester_(requester) {}

  unsigned route(unsigned line, uint8_t vector, bool level) override;

private:
  Unit &unit_;
  const uint32_t requester_;

  // One more than each line's entry, or zero for a line without one. A line keeps its entry.
  unsigned taken_[kWiredLineCount] = {};
};

class Unit final : public iommu::Unit {
public:
  explicit Unit(const DmarBlock &block);

  // Prints what the unit is, the state firmware left it in and the devices behind it.
  void describe() const;

  // Leaves to `other` the requesters DMAR names for it, which a unit for everything else would
  // otherwise take for its own.
  void leaveTo(const Unit &other) {
    if ((&other != this) && (other.segment_ == segment_)) {
      elsewhere_.insert(elsewhere_.end(), other.own_.begin(), other.own_.end());
    }
  }

  // Whether every function behind the unit is a display controller.
  bool graphicsAlone() const { return graphicsAlone_; }

  // Turns the unit on with every requester blocked, raising its fault interrupt by `message` and
  // `data`, and remapping interrupts if it can and `remap` says to. False, with a line saying why,
  // if it is left as firmware left it: `refusal`, where that is given, or a unit the kernel cannot
  // drive. `reserved` is the requesters DMAR says must reach memory at its own address, which the
  // kernel does not map.
  bool start(const char *refusal, const std::vector<Requesters> &reserved, bool remap,
             uint64_t message, uint32_t data);

  // Whether DMAR names the I/O APIC firmware calls `id` for this unit.
  bool namesIoApic(uint8_t id) const;

  bool covers(uint32_t requester) const override {
    auto named = [&](const std::vector<Requesters> &runs) {
      return std::any_of(runs.begin(), runs.end(),
                         [&](const Requesters &run) { return run.contain(requester); });
    };
    return named(own_) ||
           (everythingElse_ && ((requester >> 16) == segment_) && !named(elsewhere_));
  }

  // An I/O APIC's requester, whose entries a device with the same one could raise.
  bool keeps(uint32_t requester) const override {
    return std::find(ioApics_.begin(), ioApics_.end(), requester) != ioApics_.end();
  }

  iommu::Tables *attach(uint32_t requester) override;

  // The registers lost everything; the tables and queue in memory are as the kernel left them.
  void resume() override { program(); }

  physaddr_t registers() const override { return registersAt_; }
  size_t registersSize() const override { return registersSize_; }

  unsigned levels() const { return levels_; }
  bool largePages() const { return abilities_.largePages; }
  uint64_t snoop() const { return abilities_.forcesSnoop ? kForceSnoop : 0; }

  // A page of zeros the unit can read as a table.
  physaddr_t allocateTable();

  // Makes stores to the unit's tables visible to it. Every one is followed by this before the unit
  // can come to read it.
  void publish(const void *start, size_t size) const {
    if (abilities_.coherent) {
      storeBarrier();
    } else {
      writeBackToMemory(start, size);
    }
  }

  // Discards what the unit cached of a domain's tables for `count` pages from `address`, and of the
  // tables that lead to them, and waits for it to confirm.
  void invalidate(uint16_t domain, uint64_t address, size_t count);

  // Makes new entries in a domain's tables visible. Only a unit that caches entries that are not
  // present needs telling, as one a virtual machine monitor models may.
  void entered(uint16_t domain, uint64_t address, size_t count) {
    if (abilities_.cachesAbsentEntries) {
      invalidate(domain, address, count);
    }
  }

  bool remapsInterrupts() const { return remaps_; }

  // Takes a free entry of the interrupt table. Throws OutOfMemoryException if there is none.
  unsigned takeInterrupt();

  // Has `requester` raise `vector` on the processor with APIC ID `destination` through an entry
  // taken, in place of what the entry held. `flags` are the first word's others.
  void setInterrupt(unsigned index, uint32_t requester, uint32_t destination, uint8_t vector,
                    uint64_t flags);

  // Empties an entry, waits for the unit to confirm it no longer uses it, and gives it back.
  void releaseInterrupt(unsigned index);

  // Takes and reports the faults recorded, from the DPC the units share.
  void drain();

private:
  struct Descriptor {
    uint64_t words[2];
  };

  uint64_t read64(size_t offset) const {
    return *reinterpret_cast<const volatile uint64_t *>(registers_ + offset);
  }

  uint32_t read32(size_t offset) const {
    return *reinterpret_cast<const volatile uint32_t *>(registers_ + offset);
  }

  void write64(size_t offset, uint64_t value) {
    *reinterpret_cast<volatile uint64_t *>(registers_ + offset) = value;
  }

  void write32(size_t offset, uint32_t value) {
    *reinterpret_cast<volatile uint32_t *>(registers_ + offset) = value;
  }

  // Waits for the bits of `mask` in a register to read as `wanted`.
  void await(size_t offset, uint32_t mask, uint32_t wanted) const;

  // Has the unit turn on or off, or do once, what `bit` of the global command register says, and
  // waits until it has.
  void command(uint32_t bit, bool on);

  void program();
  uint64_t *contextEntry(uint32_t requester);
  void invalidateContext(uint32_t requester, uint16_t domain);
  void storeInterrupt(unsigned index, uint64_t low, uint64_t high);
  void put(const Descriptor &descriptor);
  void submit(const Descriptor *descriptors, size_t count);

  void report(uint32_t requester, uint64_t information, uint32_t reason);
  void silence(uint32_t requester, bool interrupt);

  const uint16_t segment_;
  const bool everythingElse_;
  const physaddr_t registersAt_;
  const size_t registersSize_;
  const DmarScopeRange scopes_;

  // The requesters DMAR names for this unit, and those it names for others.
  std::vector<Requesters> own_;
  std::vector<Requesters> elsewhere_;

  // The requesters its I/O APICs present.
  std::vector<uint32_t> ioApics_;
  bool graphicsAlone_ = false;

  // Null if the registers DMAR gives cannot be mapped.
  volatile uint8_t *registers_ = nullptr;
  Abilities abilities_{0, 0};
  unsigned levels_ = 0;

  physaddr_t root_ = 0;
  physaddr_t queueAt_ = 0;
  physaddr_t completion_ = 0;

  // The interrupt remapping table, whether the unit uses it, whether its destinations are x2APIC
  // IDs, and which entries are taken, a bit each: taken and given back without a lock, since an
  // entry's holder alone writes it.
  physaddr_t interrupts_ = 0;
  bool remaps_ = false;
  bool extendedDestinations_ = false;
  std::atomic<uint64_t> interruptsTaken_[kInterruptEntries / 64] = {};

  uint8_t *queue_ = nullptr;
  size_t descriptorBytes_ = sizeof(Descriptor);

  // Where the kernel writes the next descriptor, and the value the last wait stores. The unit has
  // taken every descriptor before submit() returns, so the queue is empty between calls.
  uint32_t queueTail_ = 0;
  uint32_t sequence_ = 0;
  Spinlock queueLock_{"vt-d queue"};

  // Held to write a context entry.
  Spinlock contextLock_{"vt-d contexts"};

  // Domain IDs, from 1: a unit that caches absent entries has them under 0. Taken only in attach,
  // which the translations' lock serializes.
  uint32_t nextDomain_ = 1;

  uint64_t message_ = 0;
  uint32_t messageData_ = 0;

  // The second faults are being counted in: the lines shown and faults not shown, and a requester
  // with how many more faults than all others together it has made since the count was last zero.
  uint64_t windowStart_ = 0;
  unsigned linesInWindow_ = 0;
  uint64_t notShown_ = 0;
  uint32_t loudest_ = 0;
  unsigned loudestLead_ = 0;

  // Whether the unit has been told to raise no more fault interrupts.
  bool muted_ = false;
  Spinlock faultLock_{"vt-d faults"};
};

uint64_t *Domain::entry(uint64_t address, unsigned level, bool create) {
  auto table = root_;
  for (auto at = unit_.levels();; --at) {
    auto slot = tableAt(table) + ((address >> (12 + 9 * (at - 1))) & (kTableEntries - 1));
    if (at == level) {
      return slot;
    }

    if (!(*slot & (kRead | kWrite))) {
      if (!create) {
        return nullptr;
      }

      // The entry's permissions limit those below it, so it allows everything.
      *slot = unit_.allocateTable() | kRead | kWrite;
      unit_.publish(slot, sizeof(*slot));
    }

    // Addresses being entered are free, and those removed go by whole large pages.
    assert(!(*slot & kLarge));
    table = *slot & kAddressMask;
  }
}

bool Domain::fitsLarge(uint64_t address, const physaddr_t *frames, size_t count) const {
  if (!unit_.largePages() || (count < kLargePages) || (address % kLargeSize) ||
      (frames[0] % kLargeSize)) {
    return false;
  }

  for (size_t i = 1; i < kLargePages; ++i) {
    if (frames[i] != frames[0] + i * kPageSize) {
      return false;
    }
  }
  return true;
}

void Domain::map(uint64_t address, const physaddr_t *frames, size_t count) {
  auto flags = kRead | kWrite | unit_.snoop();
  for (size_t i = 0; i < count;) {
    auto at = address + i * kPageSize;
    if (fitsLarge(at, frames + i, count - i)) {
      auto slot = entry(at, 2, true);
      auto replaced = *slot;
      *slot = (frames[i] & kAddressMask) | flags | kLarge;
      unit_.publish(slot, sizeof(*slot));

      // A table from smaller pages these addresses had before, with nothing left in it, which the
      // unit may still remember the way to.
      if (replaced & (kRead | kWrite)) {
        unit_.invalidate(id_, at, kLargePages);
        freePage(replaced & kAddressMask);
        countKernelPages(KernelUse::kDevices, -1);
      }

      i += kLargePages;
      continue;
    }

    // As many as the last table holds, which is as far as the next address a large page could be
    // at.
    auto slot = entry(at, 1, true);
    auto run = std::min<size_t>(count - i, kTableEntries - ((at / kPageSize) % kTableEntries));
    for (size_t j = 0; j < run; ++j) {
      slot[j] = (frames[i + j] & kAddressMask) | flags;
    }
    unit_.publish(slot, run * sizeof(*slot));
    i += run;
  }

  unit_.entered(id_, address, count);
}

void Domain::unmap(uint64_t address, size_t count) {
  for (size_t i = 0; i < count;) {
    auto at = address + i * kPageSize;
    auto run = std::min<size_t>(count - i, kTableEntries - ((at / kPageSize) % kTableEntries));
    auto slot = entry(at, 2, false);
    if (slot && (*slot & kLarge)) {
      *slot = 0;
      unit_.publish(slot, sizeof(*slot));
    } else if (slot && (*slot & (kRead | kWrite))) {
      auto last = entry(at, 1, false);
      std::fill_n(last, run, 0);
      unit_.publish(last, run * sizeof(*last));
    }
    i += run;
  }

  unit_.invalidate(id_, address, count);
}

bool Domain::remapsInterrupts() const { return unit_.remapsInterrupts(); }

unsigned Domain::enterInterrupt(uint64_t &address, uint32_t &data) {
  // The message as the processors' controller takes it: a fixed or arbitrated interrupt to an 8-bit
  // APIC ID.
  auto mode = (data >> kMessageModeShift) & 7;
  if (((address & ~uint64_t{0xfffff}) != kInterruptWindow) ||
      ((mode != kModeFixed) && (mode != kModeArbitrated))) {
    throw InvalidParameterException();
  }

  auto index = unit_.takeInterrupt();
  unit_.setInterrupt(index, requester_,
                     static_cast<uint32_t>((address >> kMessageDestinationShift) & 0xff),
                     static_cast<uint8_t>(data),
                     (uint64_t{mode} << kInterruptModeShift) |
                         ((address & kMessageLogical) ? kInterruptLogical : 0));

  address = kInterruptWindow | kMessageRemapped | (uint64_t{index & 0x7fff} << kMessageIndexShift) |
            (uint64_t{index >> 15} << kMessageIndexLastShift);
  data = 0;
  return index;
}

void Domain::removeInterrupt(unsigned entry) { unit_.releaseInterrupt(entry); }

// Level triggered as the redirection entry is, since the end of a level-triggered interrupt reaches
// the I/O APIC only if the processor took it for one.
unsigned IoApicEntries::route(unsigned line, uint8_t vector, bool level) {
  if (!taken_[line]) {
    taken_[line] = unit_.takeInterrupt() + 1;
  }

  auto index = taken_[line] - 1;
  unit_.setInterrupt(index, requester_, static_cast<uint32_t>(pcb(0)->apicId), vector,
                     level ? kInterruptLevelTriggered : 0);
  return index;
}

Unit::Unit(const DmarBlock &block)
    : segment_(block.segment), everythingElse_(block.everythingElse), registersAt_(block.registers),
      registersSize_(static_cast<size_t>(block.registersSize)), scopes_(block.scopes) {
  graphicsAlone_ = !everythingElse_;
  for (const auto &scope : scopes_) {
    if (scope.kind == DmarScope::Kind::kHpet) {
      continue;
    }

    auto before = own_.size();
    addRequesters(segment_, scope, own_);
    if ((scope.kind == DmarScope::Kind::kIoApic) && (own_.size() != before)) {
      ioApics_.push_back(own_.back().first);
    }
    if ((scope.kind != DmarScope::Kind::kFunction) || (own_.size() == before) ||
        (readConfiguration(own_.back().first, kPciBaseClass, 0) != kClassDisplay)) {
      graphicsAlone_ = false;
    }
  }
  graphicsAlone_ = graphicsAlone_ && !own_.empty();

  if (registersAt_ && !(registersAt_ % kPageSize)) {
    registers_ = static_cast<volatile uint8_t *>(mapIoSpace(registersAt_, registersSize_,
                                                            MemoryPermissions::kReadWrite,
                                                            MemoryCache::kStrongUncacheable));
    abilities_ = Abilities(read64(kCapabilities), read64(kExtendedCapabilities));
  }
}

void Unit::describe() const {
  printf("VT-d: unit at %llx in segment %u, with %zu KB of registers\n",
         static_cast<unsigned long long>(registersAt_), segment_, registersSize_ / 1024);
  if (!registers_) {
    return;
  }

  auto version = read32(kVersion);
  auto status = read32(kGlobalStatus);
  printf("VT-d:   version %u.%u, capabilities %016llx, extended capabilities %016llx\n",
         (version >> 4) & 0xf, version & 0xf,
         static_cast<unsigned long long>(read64(kCapabilities)),
         static_cast<unsigned long long>(read64(kExtendedCapabilities)));
  printf("VT-d:   %u-bit addresses, %u domains, large pages %s, tables %s, snooping %s\n",
         abilities_.addressBits, abilities_.domains, abilities_.largePages ? "yes" : "no",
         abilities_.coherent ? "coherent" : "written back",
         abilities_.forcesSnoop ? "forced" : "left to the device");
  printf("VT-d:   %s at the hand-off: status %08x, faults %08x\n",
         (status & kTranslation) ? "translating" : "off", status, read32(kFaultStatus));

  for (const auto &scope : scopes_) {
    uint32_t requester = 0;
    if (!resolve(segment_, scope, requester)) {
      continue;
    }

    switch (scope.kind) {
    case DmarScope::Kind::kFunction:
      printf("VT-d:   function %s\n", name(requester).text);
      break;
    case DmarScope::Kind::kBridge:
      printf("VT-d:   bridge %s and what is below it\n", name(requester).text);
      break;
    case DmarScope::Kind::kIoApic:
      printf("VT-d:   I/O APIC %u as %s\n", scope.id, name(requester).text);
      break;
    case DmarScope::Kind::kHpet:
      printf("VT-d:   HPET %u as %s\n", scope.id, name(requester).text);
      break;
    case DmarScope::Kind::kAcpiDevice:
      printf("VT-d:   ACPI device %u as %s\n", scope.id, name(requester).text);
      break;
    }
  }
  if (everythingElse_) {
    printf("VT-d:   every function no other unit names\n");
  }
}

physaddr_t Unit::allocateTable() {
  auto table = allocatePage(true);
  countKernelPages(KernelUse::kDevices, 1);
  publish(tableAt(table), kPageSize);
  return table;
}

void Unit::await(size_t offset, uint32_t mask, uint32_t wanted) const {
  auto start = getMonotonicTicks();
  while ((read32(offset) & mask) != wanted) {
    if (getMonotonicTicks() - start > kTimeout) {
      panic("A VT-d unit did not take a command; iommu=0 on the boot command line leaves it alone");
    }

    cpuRelax();
  }
}

void Unit::command(uint32_t bit, bool on) {
  auto state = read32(kGlobalStatus) & ~kOnce;
  write32(kGlobalCommand, on ? (state | bit) : (state & ~bit));
  await(kGlobalStatus, bit, on ? bit : 0);
}

void Unit::put(const Descriptor &descriptor) {
  auto at = queue_ + queueTail_;
  memset(at, 0, descriptorBytes_);
  memcpy(at, &descriptor, sizeof(descriptor));
  queueTail_ = static_cast<uint32_t>((queueTail_ + descriptorBytes_) % kQueueBytes);
}

void Unit::submit(const Descriptor *descriptors, size_t count) {
  Spinlock::Region lock(queueLock_);
  auto stored = static_cast<volatile uint32_t *>(physicalAddressToVirtual(completion_));
  auto start = getMonotonicTicks();
  for (;;) {
    for (size_t i = 0; i < count; ++i) {
      put(descriptors[i]);
    }

    // The unit stores the value only once every descriptor before it has completed, which for an
    // invalidation means the unit no longer uses what it invalidated.
    auto sequence = ++sequence_;
    put(Descriptor{{(uint64_t{sequence} << kWaitDataShift) | kWaitStore | kWait, completion_}});
    storeBarrier();
    write32(kQueueTail, queueTail_);

    auto unanswered = false;
    for (unsigned spins = 1; (*stored != sequence) && !unanswered; ++spins) {
      cpuRelax();

      // Reading a register takes far longer than looking at memory, so only now and then.
      if (spins % 64) {
        continue;
      }

      // Every descriptor is the kernel's own, so one the unit refuses is a kernel bug, and memory
      // must not be freed while the unit might still use it.
      auto status = read32(kFaultStatus);
      if (status & kQueueError) {
        panic("A VT-d unit refused an invalidation the kernel asked for");
      }

      if (getMonotonicTicks() - start > kTimeout) {
        panic("A VT-d unit did not complete the kernel's invalidations");
      }

      // A device whose address translation cache the hardware manages did not answer. The unit
      // dropped the waits it had, and goes on once the error is cleared.
      unanswered = (status & kQueueTimeout) != 0;
    }

    if (!unanswered) {
      return;
    }
    write32(kFaultStatus, kQueueTimeout);
  }
}

void Unit::invalidate(uint16_t domain, uint64_t address, size_t count) {
  auto first = address / kPageSize;
  auto order = static_cast<unsigned>(std::bit_width(first ^ (first + count - 1)));
  auto drains =
      (abilities_.drainsReads ? kDrainReads : 0) | (abilities_.drainsWrites ? kDrainWrites : 0);

  Descriptor pages{{kInvalidatePages | drains | (uint64_t{domain} << kDescriptorDomainShift), 0}};
  if (abilities_.somePages && (order <= abilities_.mostPagesOrder)) {
    // The block of 2^order pages that holds them all.
    pages.words[0] |= kSomePages;
    pages.words[1] = ((first >> order) << order) * kPageSize | order;
  } else {
    pages.words[0] |= kOneDomain;
  }
  submit(&pages, 1);
}

// Has the unit read a requester's context entry again, and forget the pages of the domain it named.
void Unit::invalidateContext(uint32_t requester, uint16_t domain) {
  auto drains =
      (abilities_.drainsReads ? kDrainReads : 0) | (abilities_.drainsWrites ? kDrainWrites : 0);
  auto id = uint64_t{domain} << kDescriptorDomainShift;
  Descriptor both[] = {
      {{kInvalidateContexts | kOneDevice | id |
            (uint64_t{requester & 0xffff} << kDescriptorSourceShift),
        0}},
      {{kInvalidatePages | kOneDomain | drains | id, 0}},
  };
  submit(both, std::size(both));
}

// A requester's context entry, making its bus's table if there is none. The caller holds the
// contexts' lock.
uint64_t *Unit::contextEntry(uint32_t requester) {
  auto bus = tableAt(root_) + size_t{(requester >> 8) & 0xff} * kEntryWords;
  if (!(bus[0] & kPresent)) {
    bus[0] = allocateTable() | kPresent;
    publish(bus, kEntryWords * sizeof(*bus));

    // Where absent entries are cached, this one's absence was, for the whole bus.
    if (abilities_.cachesAbsentEntries) {
      Descriptor all{{kInvalidateContexts | kEverything, 0}};
      submit(&all, 1);
    }
  }

  return tableAt(bus[0] & kAddressMask) + size_t{requester & 0xff} * kEntryWords;
}

iommu::Tables *Unit::attach(uint32_t requester) {
  if (nextDomain_ >= abilities_.domains) {
    throw OutOfMemoryException();
  }

  auto root = allocateTable();
  auto id = static_cast<uint16_t>(nextDomain_++);
  auto domain = new Domain(*this, requester, id, root);

  // The first word last, since it alone says whether the entry is present. Nothing is cached of a
  // domain ID nothing has used, nor of an absent entry except by a unit that says so.
  Spinlock::Region lock(contextLock_);
  auto entry = contextEntry(requester);
  entry[1] = (uint64_t{id} << kContextDomainShift) | (levels_ - 2);
  storeBarrier();
  __atomic_store_n(&entry[0], root | kPresent, __ATOMIC_RELEASE);
  publish(entry, kEntryWords * sizeof(*entry));
  if (abilities_.cachesAbsentEntries) {
    invalidateContext(requester, 0);
  }

  return domain;
}

unsigned Unit::takeInterrupt() {
  for (unsigned word = 0; word < std::size(interruptsTaken_); ++word) {
    auto taken = interruptsTaken_[word].load(std::memory_order_relaxed);
    while (~taken) {
      auto bit = static_cast<unsigned>(std::countr_one(taken));
      if (interruptsTaken_[word].compare_exchange_weak(taken, taken | (uint64_t{1} << bit),
                                                       std::memory_order_acquire)) {
        return word * 64 + bit;
      }
    }
  }

  throw OutOfMemoryException();
}

// Writes an entry, its first word last, since it alone says whether the entry is present, and has
// the unit forget what it cached of it. Always told, since one may cache an entry as absent.
void Unit::storeInterrupt(unsigned index, uint64_t low, uint64_t high) {
  auto entry = tableAt(interrupts_) + size_t{index} * kEntryWords;
  entry[1] = high;
  storeBarrier();
  __atomic_store_n(&entry[0], low, __ATOMIC_RELEASE);
  publish(entry, kEntryWords * sizeof(*entry));

  Descriptor forget{
      {kInvalidateInterrupts | kOneInterrupt | (uint64_t{index} << kDescriptorInterruptShift), 0}};
  submit(&forget, 1);
}

void Unit::setInterrupt(unsigned index, uint32_t requester, uint32_t destination, uint8_t vector,
                        uint64_t flags) {
  // Absent while its words disagree.
  if (tableAt(interrupts_)[size_t{index} * kEntryWords] & kPresent) {
    storeInterrupt(index, 0, 0);
  }

  auto to = uint64_t{extendedDestinations_ ? destination : (destination << 8)}
            << kInterruptDestinationShift;
  storeInterrupt(index, to | (uint64_t{vector} << kInterruptVectorShift) | flags | kPresent,
                 (requester & 0xffff) | kVerifyRequester);
}

void Unit::releaseInterrupt(unsigned index) {
  if (index >= kInterruptEntries) {
    return;
  }

  storeInterrupt(index, 0, 0);
  interruptsTaken_[index / 64].fetch_and(~(uint64_t{1} << (index % 64)), std::memory_order_release);
}

bool Unit::namesIoApic(uint8_t id) const {
  return std::any_of(scopes_.begin(), scopes_.end(), [id](const DmarScope &scope) {
    return (scope.kind == DmarScope::Kind::kIoApic) && (scope.id == id);
  });
}

// Gives the unit its queue and tables, turns it on and has it forget what it cached: at start,
// whatever firmware left it doing, and on waking, which lost the registers but not the memory they
// name.
void Unit::program() {
  auto status = read32(kGlobalStatus);
  if (status & kTranslation) {
    command(kTranslation, false);
  }
  if (status & kRemapping) {
    command(kRemapping, false);
  }
  if (status & kQueue) {
    auto start = getMonotonicTicks();
    while ((read64(kQueueHead) != read64(kQueueTail)) && (getMonotonicTicks() - start < kTimeout)) {
      cpuRelax();
    }
    command(kQueue, false);
  }

  // Faults from before are not this kernel's.
  for (unsigned i = 0; i < abilities_.faultRecordCount; ++i) {
    write32(abilities_.faultRecords + i * kFaultRecordBytes + 12, kFaultRecorded);
  }
  write32(kFaultStatus, kFaultOverflow | kQueueError | kQueueTimeout);
  write32(kFaultData, messageData_);
  write32(kFaultAddress, static_cast<uint32_t>(message_));
  write32(kFaultAddressHigh, static_cast<uint32_t>(message_ >> 32));
  write32(kFaultControl, muted_ ? kFaultMasked : 0);

  queueTail_ = 0;
  write64(kQueueTail, 0);
  write64(kQueueBase, queueAt_ | (abilities_.scalable ? kWideDescriptors : 0));
  command(kQueue, true);

  write64(kRootTable, root_);
  command(kSetRootTable, true);
  Descriptor everything[] = {
      {{kInvalidateContexts | kEverything, 0}},
      {{kInvalidatePages | kEverything, 0}},
  };
  submit(everything, std::size(everything));

  if (remaps_) {
    write64(kInterruptTable, interrupts_ | kInterruptTableSize |
                                 (extendedDestinations_ ? kExtendedDestinations : 0));
    command(kSetInterruptTable, true);
    Descriptor all{{kInvalidateInterrupts, 0}};
    submit(&all, 1);
    command(kRemapping, true);

    // Messages in the format a processor takes, which would pass as they are.
    if (read32(kGlobalStatus) & kUnremappedAllowed) {
      command(kUnremappedAllowed, false);
    }
  }

  command(kTranslation, true);

  // Firmware's own barrier, which would refuse devices memory the unit now lets them have.
  if (abilities_.protectsMemory && (read32(kProtectedMemory) & kProtectionEnabled)) {
    write32(kProtectedMemory, read32(kProtectedMemory) & ~kProtectionEnabled);
    await(kProtectedMemory, kProtectionStatus, 0);
  }
}

bool Unit::start(const char *refusal, const std::vector<Requesters> &reserved, bool remap,
                 uint64_t message, uint32_t data) {
  // Device addresses are RAM's own, so RAM must end within what the tables translate.
  PhysicalRange ranges[64];
  auto rangeCount = std::min(physicalRanges(ranges, std::size(ranges)), std::size(ranges));
  uint64_t top = 0;
  for (size_t i = 0; i < rangeCount; ++i) {
    top = std::max(top, ranges[i].start + ranges[i].size);
  }

  levels_ = abilities_.fourLevels ? 4 : 3;
  auto bits = std::min(abilities_.addressBits, 12 + 9 * levels_);
  if (refusal) {
    // The boot command line's.
  } else if (!registers_) {
    refusal = "its registers are not on a page of their own";
  } else if (!abilities_.queue) {
    refusal = "it has no invalidation queue";
  } else if (abilities_.flushesWriteBuffer) {
    refusal = "it holds writes in a buffer, which the kernel does not flush";
  } else if (!abilities_.fourLevels && !abilities_.threeLevels) {
    refusal = "it walks no tables of three or four levels";
  } else if (top > (uint64_t{1} << bits)) {
    refusal = "memory extends past the device addresses it translates";
  } else if (abilities_.faultRecords + abilities_.faultRecordCount * kFaultRecordBytes >
             registersSize_) {
    refusal = "its fault records are outside its registers";
  } else if (std::any_of(reserved.begin(), reserved.end(),
                         [this](const Requesters &run) { return covers(run.first); })) {
    refusal = "DMAR names memory some of its devices must reach at its own address, which the "
              "kernel does not map";
  }

  if (refusal) {
    printf("VT-d:   left as firmware left it: %s.\n", refusal);
    return false;
  }

  message_ = message;
  messageData_ = data;
  root_ = allocateTable();
  queueAt_ = allocatePage(true);
  completion_ = allocatePage(true);
  countKernelPages(KernelUse::kDevices, 2);
  queue_ = static_cast<uint8_t *>(physicalAddressToVirtual(queueAt_));
  descriptorBytes_ = sizeof(Descriptor) * (abilities_.scalable ? 2 : 1);

  remaps_ = remap && abilities_.remapsInterrupts;
  extendedDestinations_ = X2ApicMode && abilities_.extendedDestinations;
  if (remaps_) {
    interrupts_ = allocateTable();
  }

  program();
  printf("VT-d:   translating %u-bit device addresses through %u levels%s; every requester is "
         "blocked until a device is created for it.\n",
         bits, levels_,
         !remaps_                ? ", and passing interrupts unremapped"
         : extendedDestinations_ ? " and remapping interrupts to x2APIC IDs"
                                 : " and remapping interrupts");

  // Now that the unit takes the format their entries will have.
  if (remaps_) {
    for (const auto &scope : scopes_) {
      uint32_t requester = 0;
      if ((scope.kind == DmarScope::Kind::kIoApic) && resolve(segment_, scope, requester)) {
        remapIoApic(scope.id, *new IoApicEntries(*this, requester));
      }
    }
  }

  return true;
}

// Has the unit report no more of a requester's faults: by its context entry, which says so whether
// or not it is present, or for interrupts, which no entry says it for, by raising no more for any.
void Unit::silence(uint32_t requester, bool interrupt) {
  if (!interrupt) {
    try {
      Spinlock::Region lock(contextLock_);
      auto entry = contextEntry(requester);
      __atomic_fetch_or(&entry[0], kFaultsSilenced, __ATOMIC_RELEASE);
      publish(entry, sizeof(*entry));
      invalidateContext(requester, static_cast<uint16_t>(entry[1] >> kContextDomainShift));
      printf("VT-d: %s faulted %u times within a second. No more of its faults are reported.\n",
             name(requester, "pci").text, kFaultsTolerated);
      return;
    } catch (const std::exception &) {
      // No memory for its bus's table.
    }
  }

  muted_ = true;
  write32(kFaultControl, kFaultMasked);
  printf("VT-d: %s faulted %u times within a second. The unit reports no more faults.\n",
         name(requester, "pci").text, kFaultsTolerated);
}

void Unit::report(uint32_t requester, uint64_t information, uint32_t reason) {
  if (auto translation = iommu::existingTranslation(requester)) {
    translation->countFault();
  }

  auto now = getMonotonicTicks();
  if (now - windowStart_ >= 1000000) {
    if (notShown_) {
      printf("VT-d: %llu more faults were not shown.\n",
             static_cast<unsigned long long>(notShown_));
    }

    windowStart_ = now;
    linesInWindow_ = 0;
    notShown_ = 0;
    loudestLead_ = 0;
  }

  auto code = reason & 0xff;
  auto interrupt = (code >= kInterruptReasons) && (code < kInterruptReasonsEnd);
  if (linesInWindow_ < kFaultLinesPerSecond) {
    ++linesInWindow_;
    if (interrupt) {
      printf("VT-d: an interrupt its entries do not allow, from %s, naming entry %u (reason "
             "%02x).\n",
             name(requester, "pci").text, static_cast<unsigned>(information >> 48), code);
    } else {
      printf("VT-d: %s by %s, %s device address %llx (reason %02x).\n", reasonText(code),
             name(requester, "pci").text, (reason & kFaultRead) ? "reading" : "writing",
             static_cast<unsigned long long>(information & ~uint64_t{kPageSize - 1}), code);
    }
  } else {
    ++notShown_;
  }

  if (loudestLead_ && (loudest_ != requester)) {
    --loudestLead_;
    return;
  }
  loudest_ = requester;
  if (++loudestLead_ == kFaultsTolerated) {
    loudestLead_ = 0;
    silence(requester, interrupt);
  }
}

void Unit::drain() {
  Spinlock::Region lock(faultLock_);

  // Until none is in use, since the unit raises the interrupt only for a fault that finds them all
  // free.
  for (auto found = true; found && !muted_;) {
    found = false;
    for (unsigned i = 0; i < abilities_.faultRecordCount; ++i) {
      auto at = abilities_.faultRecords + i * kFaultRecordBytes;
      auto reason = read32(at + 12);
      if (!(reason & kFaultRecorded)) {
        continue;
      }

      auto information = read64(at);
      auto requester = (uint32_t{segment_} << 16) | (read32(at + 8) & 0xffff);
      write32(at + 12, kFaultRecorded);
      found = true;
      report(requester, information, reason);
    }
  }

  // Faults were lost for want of a record, and none are recorded until this is cleared.
  write32(kFaultStatus, kFaultOverflow);
}

// The units turned on. Fixed after start(), before any of them can fault.
std::vector<Unit *> Driven;

// One message interrupt and one DPC serve every unit's faults, since message lines are few.
void drainAll(void *) {
  for (auto unit : Driven) {
    unit->drain();
  }
}

Dpc FaultDpc{drainAll, nullptr};

bool faulted(void *) {
  FaultDpc.queue();
  return true;
}
} // namespace

void start() {
  const auto &tables = readTables();
  if (!tables.hasDmar) {
    DbgPrintf("No DMAR; firmware describes no VT-d unit");
    return;
  }

  printf("VT-d: DMAR for %u-bit addresses, flags %02x:%s%s%s\n", tables.dmarAddressBits,
         tables.dmarFlags,
         (tables.dmarFlags & Tables::kDmarInterrupts) ? " interrupts can be remapped"
                                                      : " interrupts cannot be remapped",
         (tables.dmarFlags & Tables::kDmarX2ApicOptOut) ? ", x2APIC not wanted" : "",
         (tables.dmarFlags & Tables::kDmarProtectedBoot) ? ", devices kept from memory at boot"
                                                         : "");

  // Never freed, even those left alone: a unit is never removed.
  std::vector<Unit *> units;
  std::vector<Requesters> reserved;
  for (const auto &block : dmarBlocks()) {
    switch (block.kind) {
    case DmarBlock::Kind::kUnit:
      units.push_back(new Unit(block));
      break;

    case DmarBlock::Kind::kReserved:
    case DmarBlock::Kind::kCaches:
      for (const auto &scope : block.scopes) {
        uint32_t requester = 0;
        if (!resolve(block.segment, scope, requester)) {
          continue;
        }

        if (block.kind == DmarBlock::Kind::kCaches) {
          printf("VT-d: %s has an address translation cache%s\n", name(requester).text,
                 block.cacheRequired ? " it needs" : "");
          continue;
        }

        printf("VT-d: memory %llx-%llx is reserved for %s\n",
               static_cast<unsigned long long>(block.start),
               static_cast<unsigned long long>(block.last), name(requester).text);
        reserved.push_back({requester, requester});
      }
      break;
    }
  }

  for (auto unit : units) {
    for (auto other : units) {
      unit->leaveTo(*other);
    }
  }

  // iommu=0 leaves every unit as firmware left it, for a machine whose devices do not work
  // translated, and iommugpu=0 the graphics device's, where it has one to itself.
  const char *refusal = nullptr;
  unsigned line = 0;
  uint64_t message = 0;
  uint32_t data = 0;
  if (!commandLineNumber("iommu", 1)) {
    refusal = "iommu=0 asks for that";
  } else if (!allocateMessageInterrupt(kNoRequester, line) ||
             !messageInterruptTarget(kNoRequester, line, 0, message, data)) {
    refusal = "no message interrupt is free for faults";
  } else {
    installInterruptHandler(static_cast<int>(line), faulted, nullptr);
    configureInterrupt(static_cast<int>(line), false, false, Irql::kDevice);
  }

  // A unit that remaps refuses an I/O APIC's interrupts unless they name an entry, which takes
  // knowing the unit and requester they come from.
  auto remap = (tables.dmarFlags & Tables::kDmarInterrupts) != 0;
  for (const auto &ioApic : IoApics) {
    if (std::none_of(units.begin(), units.end(),
                     [&](const Unit *unit) { return unit->namesIoApic(ioApic.id); })) {
      printf("VT-d: no unit is named for I/O APIC %u, so interrupts pass unremapped.\n", ioApic.id);
      remap = false;
    }
  }

  auto driveGraphics = commandLineNumber("iommugpu", 1) != 0;
  Driven.reserve(units.size());
  for (auto unit : units) {
    unit->describe();
    auto left = (!refusal && !driveGraphics && unit->graphicsAlone()) ? "iommugpu=0 asks for that"
                                                                      : refusal;
    if (unit->start(left, reserved, remap, message, data)) {
      Driven.push_back(unit);
      iommu::addUnit(*unit);
    }
  }
}
} // namespace desktop::kernel::vtd

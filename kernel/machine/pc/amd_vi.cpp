/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD I/O virtualization
 *   Desktop Kernel Core Component
 **********************************************************/
#include "amd_vi.h"

#include <algorithm>
#include <arch/apic.h>
#include <atomic>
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
#include <utility>

// Each translated requester's device table entry points at three-level tables of its own, under a
// domain ID of its own, for 39-bit device addresses, and at an interrupt remapping table of its
// own, which holds the message interrupts created for its devices and nothing else. Every other
// entry the table holds blocks its requester: valid and translating, through an empty table, with
// neither reads nor writes allowed, and its fixed and arbitrated interrupts aborted, so the unit
// refuses its accesses and logs them. The exceptions are the requesters the kernel keeps for
// itself, whose interrupts pass unremapped: those IVRS says an I/O APIC or HPET presents, and the
// unit's own function, which raises the event interrupt. See kernel/iommu.md.
//
// The kernel writes the tables and queues through the direct map and has the unit snoop them, as
// every AMD-Vi unit can (the control register's Coherent bit).
namespace desktop::kernel::amdvi {
namespace {
using namespace boot::firmware;

// Registers, all in the first 16 KB, which every unit has. Units described by IVHD types past 10h
// have performance counters up to 512 KB, which the kernel keeps processes out of with the rest.
constexpr size_t kRegisterWindow = 0x4000;
constexpr size_t kCounterWindow = 0x80000;
constexpr size_t kDeviceTableBase = 0x00;
constexpr size_t kCommandBufferBase = 0x08;
constexpr size_t kEventLogBase = 0x10;
constexpr size_t kControl = 0x18;
constexpr size_t kExclusionBase = 0x20;
constexpr size_t kExclusionLimit = 0x28;
constexpr size_t kExtendedFeatures = 0x30;
constexpr size_t kCommandHead = 0x2000;
constexpr size_t kCommandTail = 0x2008;
constexpr size_t kEventHead = 0x2010;
constexpr size_t kEventTail = 0x2018;
constexpr size_t kStatus = 0x2020;

// The control register: translation, the event log and its interrupt, the invalidation timeout,
// and the bus attributes IVHD's flags ask for, in the bit order of IVHD's flags byte.
constexpr uint64_t kControlEnable = 1;
constexpr uint64_t kControlHtTunnel = 1u << 1;
constexpr uint64_t kControlEventLog = 1u << 2;
constexpr uint64_t kControlEventInterrupt = 1u << 3;
constexpr uint64_t kControlTimeoutOneSecond = 4u << 5;
constexpr uint64_t kControlPassPostedWrites = 1u << 8;
constexpr uint64_t kControlResponsePassPostedWrites = 1u << 9;
constexpr uint64_t kControlCoherent = 1u << 10;
constexpr uint64_t kControlIsochronous = 1u << 11;
constexpr uint64_t kControlCommandBuffer = 1u << 12;

constexpr uint8_t kFlagHtTunnel = 1u << 0;
constexpr uint8_t kFlagPassPostedWrites = 1u << 1;
constexpr uint8_t kFlagResponsePassPostedWrites = 1u << 2;
constexpr uint8_t kFlagIsochronous = 1u << 3;

// The status register's event log bits, which are cleared by writing them as ones, and whether the
// command buffer is running, which stops when the unit refuses a command.
constexpr uint32_t kStatusEventOverflow = 1u << 0;
constexpr uint32_t kStatusEventInterrupt = 1u << 1;
constexpr uint32_t kStatusEventLogRunning = 1u << 3;
constexpr uint32_t kStatusCommandsRunning = 1u << 4;

// Extended features: whether INVALIDATE_IOMMU_ALL is supported.
constexpr uint64_t kFeatureInvalidateAll = 1u << 6;

// The command buffer and event log: a page each of 16-byte entries, the size given to the unit as
// a power of two in bits 59-56 of the base register.
constexpr size_t kEntryBytes = 16;
constexpr size_t kQueueBytes = kPageSize;
constexpr uint64_t kQueueLength = uint64_t{8} << 56;
constexpr uint64_t kAddressMask = 0x000ffffffffff000;

// Commands, by their code in the first word's top bits.
constexpr uint64_t kCompletionWait = uint64_t{1} << 60;
constexpr uint64_t kCompletionStore = 1;
constexpr uint64_t kInvalidateEntry = uint64_t{2} << 60;
constexpr uint64_t kInvalidatePages = uint64_t{3} << 60;
constexpr uint64_t kInvalidateInterrupts = uint64_t{5} << 60;
constexpr uint64_t kInvalidateAll = uint64_t{8} << 60;
constexpr unsigned kDomainShift = 32;

// INVALIDATE_IOMMU_PAGES's second word for every page of a domain: the largest range the size bit
// can express, directory entries included.
constexpr uint64_t kEveryPage = 0x7ffffffffffff000 | 2 | 1;

// How long the kernel waits for the unit to finish its commands, in microseconds.
constexpr uint64_t kCommandTimeout = 1000000;

// Device table entries, 32 bytes: valid, translating through tables of three levels, the tables'
// root, and whether reads and writes are allowed, in the first word; the domain ID and the system
// management field in the second; the interrupt settings in the third.
constexpr size_t kDeviceEntryWords = 4;
constexpr uint64_t kEntryValid = 1;
constexpr uint64_t kEntryTranslating = 2;
constexpr unsigned kLevels = 3;
constexpr unsigned kAddressBits = 39;
constexpr uint64_t kEntryMode = uint64_t{kLevels} << 9;
constexpr uint64_t kRead = uint64_t{1} << 61;
constexpr uint64_t kWrite = uint64_t{1} << 62;
constexpr unsigned kSystemManagementShift = 40;

// The third word's interrupt settings: whether the rest are valid (IV), without which the unit
// passes every interrupt as it is; how many entries the remapping table has, as a power of two in
// bits 1-4; the table's address, aligned to 128 bytes; and what becomes of fixed and arbitrated
// interrupts (IntCtl, bits 60-61), which are aborted, or remapped through the table. INIT, NMI,
// ExtInt and LINT messages pass by the setting bits passSettings() gives, and system management
// messages by the second word's field.
constexpr uint64_t kInterruptsValid = 1;
constexpr uint64_t kInterruptTableMask = 0x000fffffffffffc0;
constexpr uint64_t kInterruptsAborted = 0;
constexpr uint64_t kInterruptsRemapped = uint64_t{2} << 60;

// A remapping table's entries: one for each message line the processors' interrupt controller has
// (<arch/apic.h>), since no requester can hold more, in the 32-bit format whose destinations are
// 8-bit APIC IDs, which is all the kernel's messages use. Each table has a page of its own: QEMU
// 11.1.2's model reads whatever entry a message's data names, past the table's length, and a page
// otherwise empty makes those aborted too for any data below 1024.
constexpr unsigned kInterruptTableOrder = 5;
constexpr unsigned kInterruptEntries = 1u << kInterruptTableOrder;
constexpr uint64_t kInterruptTableLength = uint64_t{kInterruptTableOrder} << 1;
constexpr uint32_t kEveryEntry = ~uint32_t{0} >> (32 - kInterruptEntries);
static_assert(kInterruptLineCount - kWiredLineCount <= kInterruptEntries);
static_assert(kInterruptEntries <= 32, "Domain keeps a bit for each entry in a word");

// A remapping entry: valid, the interrupt's type (fixed or arbitrated) in bits 2-4, logical
// destination mode in bit 6, the destination APIC ID in bits 8-15 and the vector in 16-23.
constexpr uint32_t kRemapValid = 1;
constexpr unsigned kRemapTypeShift = 2;
constexpr uint32_t kRemapLogical = 1u << 6;
constexpr unsigned kRemapDestinationShift = 8;
constexpr unsigned kRemapVectorShift = 16;

// The interrupt window as a message names it: 0xFEExxxxx, the destination APIC ID in bits 12-19
// and logical destination mode in bit 2; and its data, the vector in bits 0-7 and the delivery
// mode in bits 8-10. A remapped message writes the window's first address, with the entry's index
// as its data, which is below 256, so its delivery mode reads as fixed.
constexpr uint64_t kInterruptWindow = 0xfee00000;
constexpr unsigned kMessageDestinationShift = 12;
constexpr uint64_t kMessageLogical = 1u << 2;
constexpr unsigned kMessageModeShift = 8;
constexpr uint32_t kModeFixed = 0;
constexpr uint32_t kModeArbitrated = 1;

// Page table entries: present, the level of the table a directory entry leads to, and for a page
// coherence forced on whatever the device asked, since the kernel maps device memory write-back.
constexpr uint64_t kPresent = 1;
constexpr unsigned kNextLevelShift = 9;
constexpr uint64_t kForceCoherent = uint64_t{1} << 60;

// Events, by their code in the first word's top bits: the requester in its low 16 bits, flags in
// bits 48-59 and the address in the second word.
constexpr unsigned kIllegalEntry = 0x1;
constexpr unsigned kPageFault = 0x2;
constexpr unsigned kDeviceTableError = 0x3;
constexpr unsigned kPageTableError = 0x4;
constexpr unsigned kIllegalCommand = 0x5;
constexpr unsigned kCommandError = 0x6;
constexpr unsigned kIotlbTimeout = 0x7;
constexpr unsigned kInvalidRequest = 0x8;
constexpr uint64_t kFaultInterrupt = uint64_t{1} << 51;
constexpr uint64_t kFaultPresent = uint64_t{1} << 52;
constexpr uint64_t kFaultWrite = uint64_t{1} << 53;

// How many events a unit reports a second; a device looping on a bad address faults at bus speed.
constexpr unsigned kEventLinesPerSecond = 8;

// The MSI capability of the unit's PCI function, through which the unit raises its event
// interrupt: its control word, with the enable and 64-bit bits, then the address and data.
constexpr uint8_t kCapabilityMsi = 0x05;
constexpr size_t kPciCommand = 0x04;
constexpr size_t kPciStatus = 0x06;
constexpr size_t kPciCapabilities = 0x34;
constexpr uint16_t kPciStatusCapabilities = 1u << 4;
constexpr uint16_t kPciCommandBusMaster = 1u << 2;
constexpr uint16_t kMsiEnable = 1u << 0;
constexpr uint16_t kMsiMultiple = 7u << 4;
constexpr uint16_t kMsi64 = 1u << 7;

// The unit's capability block in its PCI function's configuration space: a header saying what the
// unit does, then the base address register, low half first, whose bit 0 enables the registers.
constexpr uint32_t kCapabilityId = 0x0f;
constexpr uint32_t kCapabilityIotlb = 1u << 24;
constexpr uint32_t kCapabilityNpCache = 1u << 26;
constexpr uint32_t kCapabilityEfr = 1u << 27;
constexpr uint32_t kCapabilityBaseLow = 4;
constexpr uint32_t kCapabilityBaseHigh = 8;

// IVinfo's fields.
constexpr uint32_t kInformationEfr = 1u << 0;
constexpr unsigned kInformationPhysicalShift = 8;
constexpr unsigned kInformationVirtualShift = 15;
constexpr uint32_t kInformationSizeMask = 0x7f;

// More units than any PC has. Bounds the record of units already described.
constexpr size_t kMaxUnits = 16;

struct RequesterName {
  char text[8];
};

RequesterName name(Requester requester) {
  RequesterName name;
  snprintf(name.text, sizeof(name.text), "%02x:%02x.%x", requester >> 8, (requester >> 3) & 0x1f,
           requester & 7);
  return name;
}

// A run of requesters as "requester 00:01.0" or "requesters 00:01.0-ff:1f.6".
struct RequesterRunName {
  char text[32];
};

RequesterRunName name(Requester first, Requester last) {
  RequesterRunName run;
  if ((first == 0) && (last == 0xffff)) {
    snprintf(run.text, sizeof(run.text), "every requester");
  } else if (first == last) {
    snprintf(run.text, sizeof(run.text), "requester %s", name(first).text);
  } else {
    snprintf(run.text, sizeof(run.text), "requesters %s-%s", name(first).text, name(last).text);
  }

  return run;
}

// Appends to `text` as snprintf would, keeping it terminated when it fills.
template <typename... Arguments>
void append(char *text, size_t capacity, size_t &used, const char *format, Arguments... arguments) {
  if (used >= capacity) {
    return;
  }

  auto length = snprintf(text + used, capacity - used, format, arguments...);
  if (length > 0) {
    used = std::min(capacity - 1, used + static_cast<size_t>(length));
  }
}

// What a DTE setting byte lets through, as ", passing INIT, NMI" and so on, or nothing when it
// passes nothing. These are the messages interrupt remapping blocks from a driver's device.
void describeSettings(uint8_t settings, uint32_t extended, char *text, size_t capacity) {
  struct Pass {
    uint8_t bit;
    const char *name;
  };
  static constexpr Pass kPasses[] = {
      {1 << 0, "INIT"}, {1 << 1, "ExtInt"}, {1 << 2, "NMI"}, {1 << 6, "LINT0"}, {1 << 7, "LINT1"},
  };

  size_t used = 0;
  text[0] = 0;
  const char *separator = ", passing ";
  for (const auto &pass : kPasses) {
    if (settings & pass.bit) {
      append(text, capacity, used, "%s%s", separator, pass.name);
      separator = ", ";
    }
  }

  if (auto management = (settings >> 4) & 3) {
    append(text, capacity, used, ", system management %u", management);
  }

  if (extended) {
    append(text, capacity, used, ", extended settings %08x", extended);
  }
}

void describeEntry(const IvhdEntry &entry) {
  char settings[96];
  describeSettings(entry.settings, entry.extendedSettings, settings, sizeof(settings));

  switch (entry.kind) {
  case IvhdEntry::Kind::kAll:
  case IvhdEntry::Kind::kRequesters:
    printf("AMD-Vi:   %s%s\n", name(entry.first, entry.last).text, settings);
    break;

  case IvhdEntry::Kind::kAlias:
    printf("AMD-Vi:   %s as %s%s\n", name(entry.first, entry.last).text, name(entry.source).text,
           settings);
    break;

  case IvhdEntry::Kind::kSpecial: {
    auto variety = (entry.variety == IvhdEntry::kIoApic) ? "I/O APIC"
                   : (entry.variety == IvhdEntry::kHpet) ? "HPET"
                                                         : "special device";
    printf("AMD-Vi:   %s %u as %s%s\n", variety, entry.handle, name(entry.source).text, settings);
    break;
  }

  case IvhdEntry::Kind::kAcpiDevice:
    printf("AMD-Vi:   ACPI device %s%s%s%s%s%s as %s%s\n", entry.hid, entry.cid[0] ? " (" : "",
           entry.cid, entry.cid[0] ? ")" : "", entry.uid[0] ? " UID " : "", entry.uid,
           name(entry.first).text, settings);
    break;
  }
}

// The unit's capability block, through MCFG. The base address register should agree with IVHD,
// and the header says whether the unit caches entries that are not present (NpCache), which decides
// whether a new mapping needs an invalidation.
void describeCapability(const IvhdBlock &unit) {
  physaddr_t configuration = 0;
  if (!configurationAddress(unit.segment, unit.requester >> 8, (unit.requester >> 3) & 0x1f,
                            unit.requester & 7, configuration)) {
    printf("AMD-Vi:   MCFG does not map the unit's own function.\n");
    return;
  }

  auto offset = unit.capabilityOffset;
  if ((offset < 0x40) || (offset > kPageSize - 12) || (offset & 3)) {
    printf("AMD-Vi:   the capability offset %x is not in configuration space.\n", offset);
    return;
  }

  auto space = static_cast<const volatile uint8_t *>(mapIoSpace(
      configuration, kPageSize, MemoryPermissions::kRead, MemoryCache::kStrongUncacheable));
  auto read = [&](uint32_t at) { return *reinterpret_cast<const volatile uint32_t *>(space + at); };
  auto header = read(offset);
  auto base =
      (uint64_t{read(offset + kCapabilityBaseHigh)} << 32) | read(offset + kCapabilityBaseLow);
  unmapIoSpace(const_cast<uint8_t *>(space));

  if ((header & 0xff) != kCapabilityId) {
    printf("AMD-Vi:   no IOMMU capability at %x: %08x.\n", offset, header);
    return;
  }

  printf("AMD-Vi:   capability %08x (IOTLB %s, NpCache %s, EFR %s), base register %llx\n", header,
         (header & kCapabilityIotlb) ? "yes" : "no", (header & kCapabilityNpCache) ? "yes" : "no",
         (header & kCapabilityEfr) ? "yes" : "no", static_cast<unsigned long long>(base));
}

// Whether firmware left the unit translating, which would have to be undone before it is
// programmed afresh.
void describeRegisters(const IvhdBlock &unit) {
  if (!unit.registers || (unit.registers % kPageSize)) {
    printf("AMD-Vi:   registers at %llx cannot be read.\n",
           static_cast<unsigned long long>(unit.registers));
    return;
  }

  auto registers = static_cast<const volatile uint8_t *>(mapIoSpace(
      unit.registers, kRegisterWindow, MemoryPermissions::kRead, MemoryCache::kStrongUncacheable));
  auto read = [&](size_t at) {
    return *reinterpret_cast<const volatile uint64_t *>(registers + at);
  };
  auto control = read(kControl);
  auto features = read(kExtendedFeatures);
  auto status = read(kStatus);
  unmapIoSpace(const_cast<uint8_t *>(registers));

  printf("AMD-Vi:   %s at the hand-off: control %016llx, status %016llx, extended features "
         "%016llx\n",
         (control & kControlEnable) ? "translating" : "off",
         static_cast<unsigned long long>(control), static_cast<unsigned long long>(status),
         static_cast<unsigned long long>(features));
}

void describeUnit(const IvhdBlock &unit) {
  printf("AMD-Vi: unit %s in segment %u, registers at %llx, described by IVHD type %02xh\n",
         name(unit.requester).text, unit.segment, static_cast<unsigned long long>(unit.registers),
         unit.type);
  describeCapability(unit);
  describeRegisters(unit);

  for (const auto &entry : unit.entries) {
    describeEntry(entry);
  }
}

void describeRange(const IvmdBlock &range) {
  char flags[64];
  size_t used = 0;
  flags[0] = 0;
  const char *separator = "";
  for (auto [bit, label] :
       {std::pair{IvmdBlock::kUnity, "unity"}, std::pair{IvmdBlock::kRead, "read"},
        std::pair{IvmdBlock::kWrite, "write"}, std::pair{IvmdBlock::kExclusion, "exclusion"}}) {
    if (range.flags & bit) {
      append(flags, sizeof(flags), used, "%s%s", separator, label);
      separator = ", ";
    }
  }

  printf("AMD-Vi: memory %llx-%llx for %s: %s\n", static_cast<unsigned long long>(range.start),
         static_cast<unsigned long long>(range.start + range.length - 1),
         name(range.first, range.last).text, used ? flags : "no flags");
}

uint32_t unitKey(const IvhdBlock &unit) { return (uint32_t{unit.segment} << 16) | unit.requester; }

// A requester as "pci00:04.0", as the Device Manager names one.
struct PciName {
  char text[16];
};

PciName pciName(uint32_t requester) {
  PciName name;
  snprintf(name.text, sizeof(name.text), "pci%02x:%02x.%x", (requester >> 8) & 0xff,
           (requester >> 3) & 0x1f, requester & 7);
  return name;
}

// The third word of a device table entry for IVHD's setting byte: whether INIT, ExtInt and NMI
// messages pass, in bits 56-58, and LINT0 and LINT1, in 62-63. They apply only to an entry whose
// interrupt settings are valid; one whose are not passes every message.
uint64_t passSettings(uint8_t settings) {
  return (uint64_t{settings & 7u} << 56) | (uint64_t{(settings >> 6) & 3u} << 62);
}

const char *eventName(unsigned code) {
  switch (code) {
  case kIllegalEntry:
    return "an access through a device table entry the unit found invalid";
  case kDeviceTableError:
    return "a hardware error reading the device table";
  case kPageTableError:
    return "a hardware error reading page tables";
  case kIllegalCommand:
    return "a command the unit refused";
  case kCommandError:
    return "a hardware error reading the command buffer";
  case kIotlbTimeout:
    return "an invalidation a device did not answer";
  case kInvalidRequest:
    return "a request the unit refused";
  default:
    return "an event";
  }
}

void storeBarrier() { asm volatile("sfence" ::: "memory"); }

class Unit;

// One translated requester's tables, under a domain ID of its own: its page tables, and its
// interrupt remapping table.
class Domain final : public iommu::Tables {
public:
  Domain(Unit &unit, Requester requester, uint16_t id, physaddr_t root, physaddr_t interrupts)
      : unit_(unit), requester_(requester), id_(id), root_(root), interrupts_(interrupts) {}

  void map(uint64_t address, const physaddr_t *frames, size_t count) override;
  void unmap(uint64_t address, size_t count) override;

  bool remapsInterrupts() const override { return true; }
  unsigned enterInterrupt(uint64_t &address, uint32_t &data) override;
  void removeInterrupt(unsigned entry) override;

  Requester requester() const { return requester_; }
  uint16_t id() const { return id_; }
  physaddr_t root() const { return root_; }
  physaddr_t interrupts() const { return interrupts_; }

private:
  // The last level's entry for `address`, making the tables above it when `create` is set, or null
  // if one is missing and it is not. Tables are never freed: a translation lasts until the machine
  // stops.
  uint64_t *entry(uint64_t address, bool create) {
    auto table = root_;
    for (unsigned level = kLevels; level > 1; --level) {
      auto slot = static_cast<uint64_t *>(physicalAddressToVirtual(table)) +
                  ((address >> (12 + 9 * (level - 1))) & 511);
      if (!(*slot & kPresent)) {
        if (!create) {
          return nullptr;
        }

        auto next = allocatePage(true);
        countKernelPages(KernelUse::kDevices, 1);

        // A directory entry's permissions limit those below it, so it allows everything. The new
        // table is zeroed before the entry that leads to it can be seen.
        __atomic_store_n(
            slot, next | (uint64_t{level - 1} << kNextLevelShift) | kRead | kWrite | kPresent,
            __ATOMIC_RELEASE);
      }

      table = *slot & kAddressMask;
    }

    return static_cast<uint64_t *>(physicalAddressToVirtual(table)) + ((address >> 12) & 511);
  }

  volatile uint32_t *interruptEntry(unsigned index) const {
    return static_cast<volatile uint32_t *>(physicalAddressToVirtual(interrupts_)) + index;
  }

  Unit &unit_;
  const Requester requester_;
  const uint16_t id_;
  const physaddr_t root_;
  const physaddr_t interrupts_;

  // Which remapping entries are in use, a bit each; taken and given back without a lock, since an
  // entry's owner alone writes it.
  std::atomic<uint32_t> interruptsTaken_{0};
};

class Unit final : public iommu::Unit {
public:
  explicit Unit(const IvhdBlock &block) : block_(block) {}

  // Turns the unit on with every requester blocked. False, with a line saying why, if it is left
  // as firmware left it: `drive` false (iommu=0), or `memoryRanges`, IVMD blocks, which name memory
  // some requester must reach at its own address and which the kernel does not map.
  bool start(bool drive, bool memoryRanges);

  bool covers(uint32_t requester) const override {
    return ((requester >> 16) == block_.segment) && ((requester & 0xffff) <= last_) &&
           describes(static_cast<Requester>(requester));
  }

  uint32_t seenAs(uint32_t requester) const override;
  bool keeps(uint32_t requester) const override;
  iommu::Tables *attach(uint32_t requester) override;

  // The registers and the unit's PCI function lost everything; the tables and queues in memory
  // are as the kernel left them.
  void resume() override { program(); }

  physaddr_t registers() const override { return block_.registers; }
  size_t registersSize() const override {
    return (block_.type == 0x10) ? kRegisterWindow : kCounterWindow;
  }

  // Discards what the unit cached of a domain's tables, and waits for it to confirm.
  void invalidate(uint16_t domain) {
    Command command{{kInvalidatePages | (uint64_t{domain} << kDomainShift), kEveryPage}};
    submit(&command, 1);
  }

  // Makes new entries in a domain's tables visible. Only a unit that caches entries that are not
  // present (NpCache in its capability header) needs telling.
  void entered(uint16_t domain) {
    if (notPresentCached_) {
      invalidate(domain);
    }
  }

  // Discards what the unit cached of a domain's interrupt remapping table, for every requester
  // whose entry points at it, and waits for it to confirm. Always told, whatever NpCache says,
  // since an entry may have been cached as not valid.
  void invalidateInterrupts(const Domain &domain) {
    forEachSeenAs(domain.requester(), [this](uint32_t first, uint32_t last) {
      invalidateEach(kInvalidateInterrupts, first, last);
    });
  }

private:
  struct Command {
    uint64_t words[2];
  };

  // Calls `use` with each run of requesters the unit sees as `devid`, itself first, as far as the
  // device table reaches.
  template <typename Use> void forEachSeenAs(Requester devid, Use use) const {
    use(devid, devid);
    for (const auto &entry : block_.entries) {
      if ((entry.kind == IvhdEntry::Kind::kAlias) && (entry.source == devid)) {
        auto last = std::min<uint32_t>(entry.last, entries_ - 1);
        if (entry.first <= last) {
          use(entry.first, last);
        }
      }
    }
  }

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

  uint16_t readFunction16(size_t offset) const {
    return *reinterpret_cast<const volatile uint16_t *>(function_ + offset);
  }

  void writeFunction16(size_t offset, uint16_t value) {
    *reinterpret_cast<volatile uint16_t *>(function_ + offset) = value;
  }

  void writeFunction32(size_t offset, uint32_t value) {
    *reinterpret_cast<volatile uint32_t *>(function_ + offset) = value;
  }

  // Whether any of IVHD's entries names `devid`.
  bool describes(Requester devid) const;

  uint64_t *deviceEntry(uint32_t devid) const {
    return static_cast<uint64_t *>(physicalAddressToVirtual(deviceTable_)) +
           size_t{devid} * kDeviceEntryWords;
  }

  void block(uint32_t devid, uint8_t settings);
  void point(uint32_t devid, const Domain &domain);
  size_t messageCapability() const;
  void programMessage();
  void program();
  void invalidateEach(uint64_t command, uint32_t first, uint32_t last);
  void put(const Command &command);
  void submit(const Command *commands, size_t count);

  static bool isr(void *context);
  static void deferred(void *context);
  void drain();
  void report(const volatile uint64_t *event);
  bool takeLine();

  const IvhdBlock block_;
  volatile uint8_t *registers_ = nullptr;
  volatile uint8_t *function_ = nullptr;
  size_t message_ = 0;
  uint64_t features_ = 0;
  bool notPresentCached_ = false;

  // The highest requester IVHD names, and how many entries the device table has, every one of them
  // made blocking before the unit is pointed at it.
  Requester last_ = 0;
  uint32_t entries_ = 0;

  // The control register as the kernel runs the unit, enable aside.
  uint64_t control_ = 0;

  physaddr_t deviceTable_ = 0;
  physaddr_t empty_ = 0;
  physaddr_t commandBuffer_ = 0;
  physaddr_t eventLog_ = 0;
  physaddr_t completion_ = 0;
  uint8_t *commands_ = nullptr;
  uint8_t *events_ = nullptr;

  // Where the kernel writes the next command, and the value the last completion wait stores.
  // Commands are consumed before submit() returns, so the buffer is empty between calls.
  uint32_t commandTail_ = 0;
  uint64_t sequence_ = 0;
  Spinlock commandLock_{"amd-vi commands"};

  unsigned line_ = 0;
  uint64_t messageAddress_ = 0;
  uint32_t messageData_ = 0;

  // Domain IDs, from 1: 0 is the blocking entries'. Taken only in attach, which the translations'
  // lock serializes.
  uint32_t nextDomain_ = 1;

  uint64_t windowStart_ = 0;
  unsigned linesInWindow_ = 0;
  uint64_t notShown_ = 0;
  Dpc dpc_{deferred, this};
  Spinlock eventLock_{"amd-vi events"};
};

void Domain::map(uint64_t address, const physaddr_t *frames, size_t count) {
  for (size_t i = 0; i < count; ++i) {
    *entry(address + i * kPageSize, true) =
        (frames[i] & kAddressMask) | kForceCoherent | kRead | kWrite | kPresent;
  }

  storeBarrier();
  unit_.entered(id_);
}

void Domain::unmap(uint64_t address, size_t count) {
  for (size_t i = 0; i < count; ++i) {
    if (auto slot = entry(address + i * kPageSize, false)) {
      *slot = 0;
    }
  }

  storeBarrier();
  unit_.invalidate(id_);
}

unsigned Domain::enterInterrupt(uint64_t &address, uint32_t &data) {
  // The message as the processors' controller takes it: a fixed or arbitrated interrupt, which
  // is what remapping entries hold, to an 8-bit APIC ID.
  auto mode = (data >> kMessageModeShift) & 7;
  if (((address & ~uint64_t{0xfffff}) != kInterruptWindow) ||
      ((mode != kModeFixed) && (mode != kModeArbitrated))) {
    throw InvalidParameterException();
  }

  auto taken = interruptsTaken_.load(std::memory_order_relaxed);
  unsigned index = 0;
  do {
    if ((taken & kEveryEntry) == kEveryEntry) {
      throw OutOfMemoryException();
    }

    index = static_cast<unsigned>(__builtin_ctz(~taken));
  } while (!interruptsTaken_.compare_exchange_weak(taken, taken | (1u << index),
                                                   std::memory_order_acquire));

  auto entry = kRemapValid | (mode << kRemapTypeShift) |
               ((address & kMessageLogical) ? kRemapLogical : 0) |
               (static_cast<uint32_t>((address >> kMessageDestinationShift) & 0xff)
                << kRemapDestinationShift) |
               ((data & 0xff) << kRemapVectorShift);
  *interruptEntry(index) = entry;
  storeBarrier();
  unit_.invalidateInterrupts(*this);

  address = kInterruptWindow;
  data = index;
  return index;
}

void Domain::removeInterrupt(unsigned entry) {
  if (entry >= kInterruptEntries) {
    return;
  }

  *interruptEntry(entry) = 0;
  storeBarrier();
  unit_.invalidateInterrupts(*this);
  interruptsTaken_.fetch_and(~(1u << entry), std::memory_order_release);
}

bool Unit::describes(Requester devid) const {
  for (const auto &entry : block_.entries) {
    switch (entry.kind) {
    case IvhdEntry::Kind::kAll:
      return true;

    case IvhdEntry::Kind::kRequesters:
    case IvhdEntry::Kind::kAlias:
      if ((devid >= entry.first) && (devid <= entry.last)) {
        return true;
      }
      break;

    case IvhdEntry::Kind::kSpecial:
      if (devid == entry.source) {
        return true;
      }
      break;

    case IvhdEntry::Kind::kAcpiDevice:
      if (devid == entry.first) {
        return true;
      }
      break;
    }
  }

  return false;
}

uint32_t Unit::seenAs(uint32_t requester) const {
  auto devid = static_cast<Requester>(requester);
  for (const auto &entry : block_.entries) {
    if ((entry.kind == IvhdEntry::Kind::kAlias) && (devid >= entry.first) &&
        (devid <= entry.last)) {
      return (uint32_t{block_.segment} << 16) | entry.source;
    }
  }

  return requester;
}

bool Unit::keeps(uint32_t requester) const {
  if ((requester >> 16) != block_.segment) {
    return false;
  }

  auto devid = static_cast<Requester>(requester);
  if (devid == block_.requester) {
    return true;
  }

  for (const auto &entry : block_.entries) {
    if ((entry.kind == IvhdEntry::Kind::kSpecial) && (entry.source == devid)) {
      return true;
    }
  }

  return false;
}

// A blocking entry: valid and translating, through a table with nothing in it, with neither reads
// nor writes allowed, and its fixed and arbitrated interrupts aborted, so the unit refuses every
// access and logs it. Other messages pass as IVHD's settings say. Domain 0, which no translation
// has.
void Unit::block(uint32_t devid, uint8_t settings) {
  auto entry = deviceEntry(devid);
  entry[3] = 0;
  entry[2] = kInterruptsValid | kInterruptsAborted | passSettings(settings);
  entry[1] = uint64_t{(settings >> 4) & 3u} << kSystemManagementShift;
  entry[0] = kEntryValid | kEntryTranslating | kEntryMode | (empty_ & kAddressMask);
}

// Points a requester's entry at a domain's tables, the first word last, since it alone decides
// whether the entry translates. Its interrupts are remapped through the domain's table, and no
// INIT, NMI, ExtInt, LINT or system management message passes, whatever IVHD says: a driver
// programs the device.
void Unit::point(uint32_t devid, const Domain &domain) {
  auto entry = deviceEntry(devid);
  entry[2] = kInterruptsValid | kInterruptsRemapped | kInterruptTableLength |
             (domain.interrupts() & kInterruptTableMask);
  entry[1] = domain.id();
  storeBarrier();
  __atomic_store_n(&entry[0],
                   kEntryValid | kEntryTranslating | kEntryMode | (domain.root() & kAddressMask) |
                       kRead | kWrite,
                   __ATOMIC_RELEASE);
  storeBarrier();
}

iommu::Tables *Unit::attach(uint32_t requester) {
  auto devid = static_cast<Requester>(requester);
  if (((requester >> 16) != block_.segment) || (devid > last_) || (nextDomain_ > 0xffff)) {
    throw OutOfMemoryException();
  }

  auto root = allocatePage(true);
  auto interrupts = allocatePage(true);
  countKernelPages(KernelUse::kDevices, 2);
  auto domain = new Domain(*this, devid, static_cast<uint16_t>(nextDomain_++), root, interrupts);

  // Its own entry, then those of the requesters IVHD says the unit sees as it. A domain ID nothing
  // has used has nothing cached, nor has an interrupt table nothing has pointed at, so only the
  // entries need reading again.
  forEachSeenAs(devid, [&](uint32_t first, uint32_t last) {
    for (auto pointed = first; pointed <= last; ++pointed) {
      point(pointed, *domain);
    }
    invalidateEach(kInvalidateEntry, first, last);
  });

  return domain;
}

void Unit::put(const Command &command) {
  auto next = static_cast<uint32_t>((commandTail_ + kEntryBytes) % kQueueBytes);
  auto start = getMonotonicTicks();
  while (next == (read64(kCommandHead) & (kQueueBytes - 1))) {
    // Full: let the unit see what is queued, which it consumes to make room.
    storeBarrier();
    write64(kCommandTail, commandTail_);
    if (getMonotonicTicks() - start > kCommandTimeout) {
      panic("The AMD-Vi unit did not consume the kernel's commands");
    }

    cpuRelax();
  }

  memcpy(commands_ + commandTail_, &command, sizeof(command));
  commandTail_ = next;
}

void Unit::submit(const Command *commands, size_t count) {
  Spinlock::Region lock(commandLock_);
  for (size_t i = 0; i < count; ++i) {
    put(commands[i]);
  }

  // The unit stores the value only once every command before it has completed, which for an
  // invalidation means the unit no longer uses what it invalidated.
  auto sequence = ++sequence_;
  put(Command{{kCompletionWait | (completion_ & 0x000ffffffffffff8) | kCompletionStore, sequence}});
  storeBarrier();
  write64(kCommandTail, commandTail_);

  auto stored = static_cast<volatile uint64_t *>(physicalAddressToVirtual(completion_));
  auto start = getMonotonicTicks();
  while (*stored != sequence) {
    // Every command is the kernel's own, so one the unit refuses, which stops the buffer, is a
    // kernel bug, and memory must not be freed while the unit might still use it.
    if (!(read32(kStatus) & kStatusCommandsRunning)) {
      panic("The AMD-Vi unit refused a command the kernel issued");
    }

    if (getMonotonicTicks() - start > kCommandTimeout) {
      panic("The AMD-Vi unit did not complete the kernel's commands");
    }

    cpuRelax();
  }
}

// Has the unit forget what it cached for each requester from `first` to `last`, with `command`:
// INVALIDATE_DEVTAB_ENTRY for the device table entries, or INVALIDATE_INTERRUPT_TABLE for the
// interrupt remapping tables they point at. In batches that fit the command buffer.
void Unit::invalidateEach(uint64_t command, uint32_t first, uint32_t last) {
  constexpr size_t kBatch = 64;
  Command batch[kBatch];
  size_t count = 0;
  for (auto devid = first; devid <= last; ++devid) {
    batch[count++] = Command{{command | devid, 0}};
    if ((count == kBatch) || (devid == last)) {
      submit(batch, count);
      count = 0;
    }
  }
}

// The offset of the MSI capability in the unit's PCI function, or zero.
size_t Unit::messageCapability() const {
  if (!(readFunction16(kPciStatus) & kPciStatusCapabilities)) {
    return 0;
  }

  // Bounded, since a malformed list could loop: 48 is the most that fit after the header.
  auto at = static_cast<size_t>(function_[kPciCapabilities] & ~3u);
  for (unsigned steps = 0; at && (steps < 48); ++steps) {
    if (function_[at] == kCapabilityMsi) {
      return at;
    }
    at = function_[at + 1] & ~3u;
  }

  return 0;
}

// Has the unit's function raise the event interrupt, which also needs it to master the bus.
void Unit::programMessage() {
  auto control = readFunction16(message_ + 2);
  writeFunction16(message_ + 2, static_cast<uint16_t>(control & ~(kMsiEnable | kMsiMultiple)));
  writeFunction32(message_ + 4, static_cast<uint32_t>(messageAddress_));
  if (control & kMsi64) {
    writeFunction32(message_ + 8, static_cast<uint32_t>(messageAddress_ >> 32));
    writeFunction16(message_ + 12, static_cast<uint16_t>(messageData_));
  } else {
    writeFunction16(message_ + 8, static_cast<uint16_t>(messageData_));
  }

  writeFunction16(message_ + 2, static_cast<uint16_t>((control & ~kMsiMultiple) | kMsiEnable));
  writeFunction16(kPciCommand, readFunction16(kPciCommand) | kPciCommandBusMaster);
}

// Gives the unit its device table, command buffer and event log, turns it on, and has it read
// every entry afresh and forget what it cached: at start, and on waking, which lost the registers
// but not the memory they name.
void Unit::program() {
  write64(kControl, 0);
  write32(kStatus, kStatusEventOverflow | kStatusEventInterrupt);
  write64(kExclusionBase, 0);
  write64(kExclusionLimit, 0);
  write64(kDeviceTableBase, (deviceTable_ & kAddressMask) | (entries_ / 128 - 1));
  write64(kCommandBufferBase, (commandBuffer_ & kAddressMask) | kQueueLength);
  write64(kCommandHead, 0);
  write64(kCommandTail, 0);
  commandTail_ = 0;
  write64(kEventLogBase, (eventLog_ & kAddressMask) | kQueueLength);
  write64(kEventHead, 0);
  write64(kEventTail, 0);
  programMessage();

  write64(kControl, control_);
  write64(kControl, control_ | kControlEnable);

  // Every entry, as Linux does, rather than INVALIDATE_IOMMU_ALL: QEMU's model starts translating
  // a requester only when told its entry changed.
  invalidateEach(kInvalidateEntry, 0, entries_ - 1);
  if (features_ & kFeatureInvalidateAll) {
    Command all{{kInvalidateAll, 0}};
    submit(&all, 1);
  } else {
    for (uint32_t domain = 0; domain < nextDomain_; ++domain) {
      invalidate(static_cast<uint16_t>(domain));
    }
    invalidateEach(kInvalidateInterrupts, 0, entries_ - 1);
  }
}

bool Unit::start(bool drive, bool memoryRanges) {
  // Device addresses are RAM's own, so RAM must end within what the tables translate.
  PhysicalRange ranges[64];
  auto rangeCount = std::min(physicalRanges(ranges, std::size(ranges)), std::size(ranges));
  uint64_t top = 0;
  for (size_t i = 0; i < rangeCount; ++i) {
    top = std::max(top, ranges[i].start + ranges[i].size);
  }

  physaddr_t configuration = 0;
  const char *refusal = nullptr;
  if (!drive) {
    refusal = "iommu=0 asks for that";
  } else if (!block_.registers || (block_.registers % kPageSize)) {
    refusal = "its registers are not on a page of their own";
  } else if (memoryRanges) {
    refusal = "IVRS names memory requesters must reach at its own address, which the kernel does "
              "not map";
  } else if (top > (uint64_t{1} << kAddressBits)) {
    refusal = "memory extends past the 39-bit device addresses its tables translate";
  } else if (!configurationAddress(block_.segment, block_.requester >> 8,
                                   (block_.requester >> 3) & 0x1f, block_.requester & 7,
                                   configuration)) {
    refusal = "MCFG does not map its own function";
  }

  if (!refusal) {
    function_ = static_cast<volatile uint8_t *>(mapIoSpace(
        configuration, kPageSize, MemoryPermissions::kReadWrite, MemoryCache::kStrongUncacheable));
    message_ = messageCapability();
    if (!message_) {
      refusal = "its function has no message interrupt for its event log";
    } else if (!allocateMessageInterrupt(block_.requester, line_) ||
               !messageInterruptTarget(block_.requester, line_, 0, messageAddress_, messageData_)) {
      refusal = "no message interrupt is free for its event log";
    }
  }

  if (refusal) {
    printf("AMD-Vi:   left as firmware left it: %s.\n", refusal);
    return false;
  }

  registers_ = static_cast<volatile uint8_t *>(mapIoSpace(block_.registers, kRegisterWindow,
                                                          MemoryPermissions::kReadWrite,
                                                          MemoryCache::kStrongUncacheable));
  features_ = read64(kExtendedFeatures);
  auto offset = block_.capabilityOffset;
  notPresentCached_ =
      (offset >= 0x40) && (offset <= kPageSize - 4) && !(offset & 3) &&
      (*reinterpret_cast<const volatile uint32_t *>(function_ + offset) & kCapabilityNpCache);

  // The device table covers every requester IVHD names, a whole number of pages of them.
  for (const auto &entry : block_.entries) {
    switch (entry.kind) {
    case IvhdEntry::Kind::kAll:
      last_ = 0xffff;
      break;
    case IvhdEntry::Kind::kRequesters:
      last_ = std::max(last_, entry.last);
      break;
    case IvhdEntry::Kind::kAlias:
      last_ = std::max({last_, entry.last, entry.source});
      break;
    case IvhdEntry::Kind::kSpecial:
      last_ = std::max(last_, entry.source);
      break;
    case IvhdEntry::Kind::kAcpiDevice:
      last_ = std::max(last_, entry.first);
      break;
    }
  }

  constexpr uint32_t kEntriesPerPage = kPageSize / (kDeviceEntryWords * 8);
  auto pages = (uint32_t{last_} + kEntriesPerPage) / kEntriesPerPage;
  unsigned order = 0;
  while ((1u << order) < pages) {
    ++order;
  }

  entries_ = pages * kEntriesPerPage;
  deviceTable_ = allocatePages(order, true);
  empty_ = allocatePage(true);
  commandBuffer_ = allocatePage(true);
  eventLog_ = allocatePage(true);
  completion_ = allocatePage(true);
  countKernelPages(KernelUse::kDevices, (int64_t{1} << order) + 4);
  commands_ = static_cast<uint8_t *>(physicalAddressToVirtual(commandBuffer_));
  events_ = static_cast<uint8_t *>(physicalAddressToVirtual(eventLog_));

  // Every entry blocks, with IVHD's settings where it gives them, applied in table order as Linux
  // does, an alias's to both requesters.
  for (uint32_t devid = 0; devid < entries_; ++devid) {
    block(devid, 0);
  }

  auto settle = [&](uint32_t first, uint32_t last, uint8_t settings) {
    for (auto devid = first; devid <= std::min(last, entries_ - 1); ++devid) {
      block(devid, settings);
    }
  };

  for (const auto &entry : block_.entries) {
    switch (entry.kind) {
    case IvhdEntry::Kind::kAll:
      settle(0, entries_ - 1, entry.settings);
      break;
    case IvhdEntry::Kind::kRequesters:
      settle(entry.first, entry.last, entry.settings);
      break;
    case IvhdEntry::Kind::kAlias:
      settle(entry.first, entry.last, entry.settings);
      settle(entry.source, entry.source, entry.settings);
      break;
    case IvhdEntry::Kind::kSpecial:
      settle(entry.source, entry.source, entry.settings);
      break;
    case IvhdEntry::Kind::kAcpiDevice:
      settle(entry.first, entry.first, entry.settings);
      break;
    }
  }

  // The requesters the kernel keeps pass their interrupts as they are: the I/O APICs' and HPET's,
  // which the kernel programs in the format a processor takes, and the unit's own function, whose
  // event interrupt is the kernel's. Their accesses stay blocked; neither does DMA.
  auto pass = [&](Requester devid) {
    if (devid < entries_) {
      deviceEntry(devid)[2] &= ~kInterruptsValid;
    }
  };

  pass(block_.requester);
  for (const auto &entry : block_.entries) {
    if (entry.kind == IvhdEntry::Kind::kSpecial) {
      pass(entry.source);
    }
  }

  // Edge-triggered, as a message is; each queues the one DPC that drains the event log.
  installInterruptHandler(static_cast<int>(line_), isr, this);
  configureInterrupt(static_cast<int>(line_), false, false, Irql::kDevice);

  control_ = kControlCoherent | kControlTimeoutOneSecond | kControlCommandBuffer |
             kControlEventLog | kControlEventInterrupt;
  if (block_.flags & kFlagHtTunnel) {
    control_ |= kControlHtTunnel;
  }
  if (block_.flags & kFlagPassPostedWrites) {
    control_ |= kControlPassPostedWrites;
  }
  if (block_.flags & kFlagResponsePassPostedWrites) {
    control_ |= kControlResponsePassPostedWrites;
  }
  if (block_.flags & kFlagIsochronous) {
    control_ |= kControlIsochronous;
  }

  program();
  printf("AMD-Vi:   translating and remapping interrupts; every requester is blocked until a "
         "device is created for it. Interrupts from the unit's own function, the I/O APICs and "
         "the HPET pass unremapped.\n");
  return true;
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
      printf("AMD-Vi: %llu more events were not shown.\n",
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
  auto code = static_cast<unsigned>(event[0] >> 60);
  auto requester = (uint32_t{block_.segment} << 16) | static_cast<uint32_t>(event[0] & 0xffff);
  auto address = static_cast<unsigned long long>(event[1]);

  if ((code == kPageFault) || (code == kIllegalEntry)) {
    if (auto translation = iommu::existingTranslation(requester)) {
      translation->countFault();
    }
  }

  if (!takeLine()) {
    return;
  }

  // A page fault carries whether it was an interrupt, whether the entry was present and whether
  // the access wrote. QEMU 11.1.2's model marks every page fault as an interrupt's, with the
  // address zero, and logs no event for an interrupt it refuses, so there every fault reads as an
  // interrupt refused at 0.
  if ((code == kPageFault) && (event[0] & kFaultInterrupt)) {
    printf("AMD-Vi: an interrupt its entries do not allow, from %s, at %llx.\n",
           pciName(requester).text, address);
  } else if (code == kPageFault) {
    printf("AMD-Vi: %s by %s, %s device address %llx.\n",
           (event[0] & kFaultPresent) ? "an access its entries forbid"
                                      : "an access to an unmapped address",
           pciName(requester).text, (event[0] & kFaultWrite) ? "writing" : "reading", address);
  } else if ((code == kIllegalEntry) || (code == kInvalidRequest) || (code == kIotlbTimeout)) {
    printf("AMD-Vi: %s, from %s, at %llx.\n", eventName(code), pciName(requester).text, address);
  } else {
    printf("AMD-Vi: %s (event %llx %llx).\n", eventName(code),
           static_cast<unsigned long long>(event[0]), address);
  }
}

void Unit::drain() {
  Spinlock::Region lock(eventLock_);

  // Cleared before the log is read, so an event the unit writes meanwhile raises the interrupt
  // again.
  auto status = read32(kStatus);
  write32(kStatus, status & (kStatusEventOverflow | kStatusEventInterrupt));

  auto head = static_cast<uint32_t>(read64(kEventHead) & (kQueueBytes - 1));
  auto tail = static_cast<uint32_t>(read64(kEventTail) & (kQueueBytes - 1));
  while (head != tail) {
    auto event = reinterpret_cast<volatile uint64_t *>(events_ + head);

    // The unit can move the tail before the entry it wrote is seen, and no entry's code is zero.
    auto start = getMonotonicTicks();
    while (!(event[0] >> 60) && (getMonotonicTicks() - start < 100)) {
      cpuRelax();
    }

    report(event);
    event[0] = 0;
    event[1] = 0;
    head = static_cast<uint32_t>((head + kEntryBytes) % kQueueBytes);
  }

  write64(kEventHead, head);

  // An overflow stops the log until it is turned off and on again, as Linux does.
  if (status & kStatusEventOverflow) {
    printf("AMD-Vi: the event log overflowed; events were lost.\n");
    write64(kControl, (control_ | kControlEnable) & ~(kControlEventLog | kControlEventInterrupt));
    auto start = getMonotonicTicks();
    while ((read32(kStatus) & kStatusEventLogRunning) &&
           (getMonotonicTicks() - start < kCommandTimeout)) {
      cpuRelax();
    }
    write32(kStatus, kStatusEventOverflow);
    write64(kControl, control_ | kControlEnable);
  }
}
} // namespace

void start() {
  const auto &tables = readTables();
  if (!tables.hasIvrs) {
    DbgPrintf("No IVRS; firmware describes no AMD-Vi unit");
    return;
  }

  auto information = tables.ivrsInformation;
  printf("AMD-Vi: IVRS information %08x: %u-bit physical and %u-bit virtual addresses, %s\n",
         information, (information >> kInformationPhysicalShift) & kInformationSizeMask,
         (information >> kInformationVirtualShift) & kInformationSizeMask,
         (information & kInformationEfr) ? "feature copies valid" : "no feature copies");

  auto memoryRanges = false;
  for (const auto &block : ivrsBlocks()) {
    if (block.kind == IvrsBlock::Kind::kMemory) {
      describeRange(block.memory);
      memoryRanges = true;
    }
  }

  // iommu=0 leaves every unit as firmware left it, for a machine whose devices do not work
  // translated.
  auto drive = commandLineNumber("iommu", 1) != 0;

  // Each unit once, from the highest IVHD type firmware gives for it, the first such block if
  // there are several.
  uint32_t described[kMaxUnits];
  size_t describedCount = 0;
  for (const auto &block : ivrsBlocks()) {
    if (block.kind != IvrsBlock::Kind::kHardware) {
      continue;
    }

    auto key = unitKey(block.hardware);
    if (std::find(described, described + describedCount, key) != described + describedCount) {
      continue;
    }

    if (describedCount == kMaxUnits) {
      printf("AMD-Vi: IVRS describes more than %zu units; the rest are not shown or used.\n",
             kMaxUnits);
      break;
    }

    auto best = block.hardware;
    for (const auto &other : ivrsBlocks()) {
      if ((other.kind == IvrsBlock::Kind::kHardware) && (unitKey(other.hardware) == key) &&
          (other.hardware.type > best.type)) {
        best = other.hardware;
      }
    }

    describeUnit(best);
    described[describedCount++] = key;

    // Never freed, even when left alone: its interrupt may already be set up, and a unit is never
    // removed.
    auto unit = new Unit(best);
    if (unit->start(drive, memoryRanges)) {
      iommu::addUnit(*unit);
    }
  }
}
} // namespace desktop::kernel::amdvi

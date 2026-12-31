/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Fixed-format firmware tables
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>
#include <kernel/memory.h>

// What the kernel needs from ACPI before user space exists, read by walking fixed-format tables
// with no namespace or AML interpreter: the MADT lists processors and interrupt controllers, the
// FADT gives the line the firmware raises its events on and the registers a suspend writes, IVRS
// describes the AMD-Vi units and DMAR the VT-d ones (kernel/iommu.md), MCFG says where each bus's
// configuration space is mapped, and PHAT may say why the machine last reset
// (kernel/watchdog.md#why-the-machine-last-reset). Everything else ACPI describes, including
// power-off and restart (which need the interpreter), belongs to the Acpi service, which runs
// ACPICA in user space.
//
// Nothing here allocates or takes a lock, and a table with a bad checksum is treated as absent.
// Only usable once the memory manager can map I/O space.
namespace desktop::kernel::boot::firmware {

// Length of the ACPI 2.0 root pointer structure; the 1.0 structure is the first 20 bytes of it.
inline constexpr size_t kRootPointerSize = 36;

struct MadtProcessor {
  // The local APIC ID, as startProcessor takes it. Wide enough for an x2APIC ID, so machines with
  // more than 254 processors can be described.
  uint32_t apicId;
  uint32_t processorId;

  // False for an empty socket or a processor disabled by the user.
  bool enabled;
};

struct MadtIoApic {
  physaddr_t address;
  uint32_t irqBase;

  // The ID DMAR and IVRS name it by.
  uint8_t id;
};

// A legacy line the firmware wired somewhere other than its number suggests, and its idle polarity
// and trigger. Stored as the table states them rather than as the controller is programmed, since
// the two disagree about polarity. A polarity or trigger the table leaves to conform to the bus
// reads as active high or edge, an ISA line's, with `polarityStated` or `triggerStated` false; the
// SCI conforms differently (see sciLine).
struct MadtInterruptOverride {
  uint32_t source;
  uint32_t globalIrq;
  bool activeLow;
  bool level;
  bool polarityStated;
  bool triggerStated;
};

// One MADT subtable the kernel uses. Other kinds (NMI sources, platform interrupts) are skipped
// during iteration, so there is no unknown kind to handle or log.
struct MadtEntry {
  enum class Kind { kProcessor, kIoApic, kInterruptOverride };

  Kind kind;
  union {
    MadtProcessor processor;
    MadtIoApic ioApic;
    MadtInterruptOverride interruptOverride;
  };
};

// Iterates over the MADT's subtables, decoding the three kinds above. A subtable with zero length
// or reaching past the table's end stops the walk: a table that contradicts itself cannot be
// trusted further.
class MadtIterator {
public:
  const MadtEntry &operator*() const { return entry_; }
  MadtIterator &operator++();
  bool operator==(const MadtIterator &other) const { return offset_ == other.offset_; }

private:
  friend class MadtRange;
  MadtIterator(const uint8_t *table, uint32_t length, uint32_t offset)
      : table_(table), length_(length), offset_(offset) {}

  // Decodes from offset_ onward, skipping unreported kinds. Leaves offset_ at length_ when done,
  // which compares equal to end().
  void decode();

  const uint8_t *table_ = nullptr;
  uint32_t length_ = 0;
  uint32_t offset_ = 0;
  MadtEntry entry_ = {};

  // Whether the table has Local APIC entries, in which case an x2APIC entry with an eight-bit ID
  // repeats one of them and is skipped.
  bool localApicEntries_ = false;
};

class MadtRange {
public:
  MadtRange() = default;
  MadtRange(const uint8_t *table, uint32_t length) : table_(table), length_(length) {}

  MadtIterator begin() const;
  MadtIterator end() const { return MadtIterator(table_, length_, length_); }

private:
  const uint8_t *table_ = nullptr;
  uint32_t length_ = 0;
};

// A run of variable-length records, as the IVRS and DMAR tables and their blocks are, decoded one
// at a time by `Decode`. Decode finds the first record at or after `offset` that it reports, sets
// `offset` to its start and `next` to the offset after it, and fills `entry`. It returns false when
// no record remains, or when a record contradicts the run's length: a table that contradicts itself
// cannot be trusted further, so the walk stops there.
template <class Entry, bool (*Decode)(const uint8_t *records, uint32_t length, uint32_t &offset,
                                      uint32_t &next, Entry &entry)>
class RecordIterator {
public:
  RecordIterator(const uint8_t *records, uint32_t length, uint32_t offset)
      : records_(records), length_(length), offset_(offset) {}

  const Entry &operator*() const { return entry_; }
  const Entry *operator->() const { return &entry_; }
  bool operator==(const RecordIterator &other) const { return offset_ == other.offset_; }

  RecordIterator &operator++() {
    offset_ = next_;
    decode();
    return *this;
  }

  // Leaves offset_ at length_ when done, which compares equal to the range's end.
  void decode() {
    if ((offset_ >= length_) || !Decode(records_, length_, offset_, next_, entry_)) {
      offset_ = length_;
    }
  }

private:
  const uint8_t *records_ = nullptr;
  uint32_t length_ = 0;
  uint32_t offset_ = 0;
  uint32_t next_ = 0;
  Entry entry_ = {};
};

template <class Entry, bool (*Decode)(const uint8_t *, uint32_t, uint32_t &, uint32_t &, Entry &)>
class RecordRange {
public:
  using Iterator = RecordIterator<Entry, Decode>;

  RecordRange() = default;
  RecordRange(const uint8_t *records, uint32_t length) : records_(records), length_(length) {}

  Iterator begin() const {
    Iterator iterator(records_, length_, 0);
    iterator.decode();
    return iterator;
  }

  Iterator end() const { return Iterator(records_, length_, length_); }

private:
  const uint8_t *records_ = nullptr;
  uint32_t length_ = 0;
};

// A PCI requester as an IOMMU names it (AMD-Vi's device ID, VT-d's source ID): bus in the high
// byte, then five bits of device and three of function. The segment is the unit's.
using Requester = uint16_t;

// One device entry of an IVHD block: the requesters the unit sees and the interrupt settings
// firmware gives them. Ranges are reported as one entry, whose start and end are two records in the
// table.
struct IvhdEntry {
  enum class Kind {
    // Settings for every requester.
    kAll,
    // The requesters `first` to `last`.
    kRequesters,
    // The requesters `first` to `last`, which the unit sees as `source` instead, such as functions
    // behind a PCI-to-PCI bridge.
    kAlias,
    // An I/O APIC or HPET, by `handle`, whose messages the unit sees from `source`.
    kSpecial,
    // A device ACPI names rather than PCI, which the unit sees as `first`.
    kAcpiDevice,
  };

  // A special device's variety.
  static constexpr uint8_t kIoApic = 1;
  static constexpr uint8_t kHpet = 2;

  Kind kind;
  Requester first;
  Requester last;
  Requester source;

  // The DTE setting byte: whether INIT, ExtInt, NMI, LINT0 and LINT1 messages pass, and how system
  // management messages are handled.
  uint8_t settings;

  // An extended select or range's second word, zero for the other kinds. Its top bit disables ATS.
  uint32_t extendedSettings;

  // kSpecial: the I/O APIC's ID or the HPET's number, and which of the two it is.
  uint8_t handle;
  uint8_t variety;

  // kAcpiDevice: the device's hardware, compatible and unique IDs as text. Empty when absent.
  char hid[9];
  char cid[9];
  char uid[24];
};

bool decodeIvhdEntry(const uint8_t *records, uint32_t length, uint32_t &offset, uint32_t &next,
                     IvhdEntry &entry);
using IvhdEntryRange = RecordRange<IvhdEntry, decodeIvhdEntry>;

// An IVHD block: one AMD-Vi unit, as one of the block types firmware describes it in. Firmware
// usually describes each unit in several, the later types adding to the first, so the kernel uses
// the highest type each unit has.
struct IvhdBlock {
  // 0x10, 0x11 or 0x40. Other types are skipped.
  uint8_t type;
  uint8_t flags;

  // The unit's own PCI function, and the offset of its capability block there.
  Requester requester;
  uint16_t capabilityOffset;
  uint16_t segment;
  physaddr_t registers;

  // The unit's MSI number and unit ID.
  uint16_t information;

  // Feature reporting for type 0x10, attributes for the later types.
  uint32_t attributes;

  // A copy of the unit's extended feature register, from type 0x11 on; zero for type 0x10.
  uint64_t extendedFeatures;

  IvhdEntryRange entries;
};

// An IVMD block: memory firmware says some requesters must reach, at its own address when the
// range is a unity one, or that they must not translate when it is an exclusion range.
struct IvmdBlock {
  static constexpr uint8_t kUnity = 1 << 0;
  static constexpr uint8_t kRead = 1 << 1;
  static constexpr uint8_t kWrite = 1 << 2;
  static constexpr uint8_t kExclusion = 1 << 3;

  // 0x20 for every requester, 0x21 for one, 0x22 for a range.
  uint8_t type;
  uint8_t flags;
  Requester first;
  Requester last;
  physaddr_t start;
  uint64_t length;
};

struct IvrsBlock {
  enum class Kind { kHardware, kMemory };

  Kind kind;
  IvhdBlock hardware;
  IvmdBlock memory;
};

bool decodeIvrsBlock(const uint8_t *records, uint32_t length, uint32_t &offset, uint32_t &next,
                     IvrsBlock &block);
using IvrsRange = RecordRange<IvrsBlock, decodeIvrsBlock>;

// One device a DMAR structure names: where it is, by the path from a bus firmware numbered, and for
// some kinds an ID of its own.
struct DmarScope {
  enum class Kind {
    // One PCI function.
    kFunction,
    // A PCI bridge, standing for every function below it.
    kBridge,
    // An I/O APIC or HPET, by `id`, whose messages the unit sees from the function the path names.
    kIoApic,
    kHpet,
    // A device ACPI names rather than PCI, by `id`.
    kAcpiDevice,
  };

  Kind kind;
  uint8_t id;

  // The bus the path starts on, then a device and function number for each hop, two bytes each:
  // every one but the last is a bridge, whose secondary bus the next is on. In the table, which
  // stays mapped. At least one hop.
  uint8_t bus;
  uint8_t hops;
  const uint8_t *path;
};

bool decodeDmarScope(const uint8_t *records, uint32_t length, uint32_t &offset, uint32_t &next,
                     DmarScope &scope);
using DmarScopeRange = RecordRange<DmarScope, decodeDmarScope>;

// One of the DMAR structures the kernel uses. The others, about root ports and memory affinity, are
// skipped.
struct DmarBlock {
  enum class Kind {
    // A unit (DRHD), and the devices behind it.
    kUnit,
    // Memory the devices named must reach at its own address (RMRR), `start` to `last`.
    kReserved,
    // Integrated devices with address translation caches of their own (SATC), which
    // `cacheRequired` says they do not work without.
    kCaches,
  };

  Kind kind;
  uint16_t segment;

  // kUnit: where its registers are and how many bytes, and whether every function of the segment
  // that no other unit names is behind it too.
  physaddr_t registers;
  uint64_t registersSize;
  bool everythingElse;

  // kReserved.
  physaddr_t start;
  physaddr_t last;

  // kCaches.
  bool cacheRequired;

  DmarScopeRange scopes;
};

bool decodeDmarBlock(const uint8_t *records, uint32_t length, uint32_t &offset, uint32_t &next,
                     DmarBlock &block);
using DmarRange = RecordRange<DmarBlock, decodeDmarBlock>;

// Why the machine last reset, as firmware records it in the Platform Health Assessment Table's
// reset reason health record (ACPI 6.5, 5.2.31.5).
struct ResetReason {
  // What asked for the reset, one bit of those the specification names, and why, one of its
  // numbers.
  uint8_t source;
  uint8_t reason;

  // The start of what the first vendor entry holds, whose meaning is the vendor's.
  uint8_t vendorSize;
  uint8_t vendor[16];
};

// Finds the record in a PHAT, whose header and checksum the caller has checked. False if it has
// none, or one cut short.
bool decodeResetReason(const uint8_t *table, uint32_t length, ResetReason &reason);

// What the tables contained. Each field is separately optional: a machine with an MADT need not
// publish anything else, and a short FADT ends before its later fields.
struct Tables {
  // An RSDP was found, passed its checksum, and its root table listed something. When false, every
  // field below is at its default; there is no partial result.
  bool valid = false;

  bool hasMadt = false;

  // The line the firmware raises its events on, published with the ACPI service's device entry so
  // the Device Manager grants it like any device's interrupt.
  bool hasSciInterrupt = false;
  uint32_t sciInterrupt = 0;

  // What suspending to RAM needs: the PM1 control ports the sleep type is written to, and the
  // FACS, whose waking vector the firmware jumps to on waking. Only I/O port control registers are
  // read; a register in memory space leaves hasSleepControl false. A zero b port means there is no
  // second register.
  bool hasSleepControl = false;
  uint16_t pm1aControlPort = 0;
  uint16_t pm1bControlPort = 0;
  physaddr_t facs = 0;

  // IVRS, with its IVinfo word: the address sizes the units support, and whether the IVHD blocks'
  // copies of the extended feature register are valid. Firmware may publish IVRS only when a
  // virtualization setting is on.
  bool hasIvrs = false;
  uint32_t ivrsInformation = 0;

  // DMAR, with the width of the addresses the machine's devices can use and its flags: that the
  // units can remap interrupts, that firmware asks for x2APIC mode not to be used, and that
  // firmware keeps devices from memory until it hands over.
  static constexpr uint8_t kDmarInterrupts = 1 << 0;
  static constexpr uint8_t kDmarX2ApicOptOut = 1 << 1;
  static constexpr uint8_t kDmarProtectedBoot = 1 << 2;
  bool hasDmar = false;
  unsigned dmarAddressBits = 0;
  uint8_t dmarFlags = 0;

  // PHAT's reset reason record.
  bool hasResetReason = false;
  ResetReason resetReason = {};
};

// Reads the tables once. Later calls return the first result without touching firmware memory, so
// use this to get the FADT after boot.
const Tables &readTables();

// The MADT's subtables, empty if there is no MADT. Valid for the life of the machine: the table
// stays mapped after readTables() returns, rather than being re-read on every query.
MadtRange madtEntries();

// IVRS's IVHD and IVMD blocks, empty if there is no IVRS. Stays mapped as the MADT does.
IvrsRange ivrsBlocks();

// DMAR's structures, empty if there is no DMAR. Stays mapped as the MADT does.
DmarRange dmarBlocks();

#ifdef DBG
// Checks the MADT decoding against tables built in memory, panicking on a mismatch.
void madtSelfTest();

// The same for the PHAT's reset reason.
void phatSelfTest();

// The same for DMAR's structures.
void dmarSelfTest();
#endif

// The physical address of a PCI function's configuration space, from MCFG. False if MCFG maps no
// such bus.
bool configurationAddress(uint16_t segment, uint8_t bus, uint8_t device, uint8_t function,
                          physaddr_t &address);
} // namespace desktop::kernel::boot::firmware

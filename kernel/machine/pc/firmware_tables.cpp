/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Fixed-format firmware tables
 *   Desktop Kernel Core Component
 **********************************************************/
#include "boot_int.h"
#include <algorithm>
#include <machine/firmware_tables.h>

namespace desktop::kernel::boot::firmware {
namespace {

// Header of every ACPI table except the RSDP. The length covers the whole table including the
// header, and the checksum covers exactly that many bytes.
struct TableHeader {
  char signature[4];
  uint32_t length;
  uint8_t revision;
  uint8_t checksum;
  char oemId[6];
  char oemTableId[8];
  uint32_t oemRevision;
  uint32_t creatorId;
  uint32_t creatorRevision;
} Packed(1);

static_assert(sizeof(TableHeader) == 36);

// The root pointer, the one table without a TableHeader. Revision 0 is ACPI 1.0 and ends after
// rsdtAddress; later revisions add the 64-bit pointer and a second checksum over the whole
// structure.
struct RootPointer {
  char signature[8];
  uint8_t checksum;
  char oemId[6];
  uint8_t revision;
  uint32_t rsdtAddress;
  uint32_t length;
  uint64_t xsdtAddress;
  uint8_t extendedChecksum;
  uint8_t reserved[3];
} Packed(1);

static_assert(sizeof(RootPointer) == 36);

constexpr size_t kRootPointerLegacySize = 20;

struct MadtHeader {
  TableHeader header;
  uint32_t localApicAddress;
  uint32_t flags;
} Packed(1);

static_assert(sizeof(MadtHeader) == 44);

struct SubtableHeader {
  uint8_t type;
  uint8_t length;
} Packed(1);

struct MadtLocalApic {
  SubtableHeader header;
  uint8_t processorId;
  uint8_t apicId;
  uint32_t flags;
} Packed(1);

struct MadtIoApicEntry {
  SubtableHeader header;
  uint8_t id;
  uint8_t reserved;
  uint32_t address;
  uint32_t globalIrqBase;
} Packed(1);

struct MadtOverride {
  SubtableHeader header;
  uint8_t bus;
  uint8_t sourceIrq;
  uint32_t globalIrq;
  uint16_t intiFlags;
} Packed(1);

struct MadtLocalX2Apic {
  SubtableHeader header;
  uint16_t reserved;
  uint32_t apicId;
  uint32_t flags;
  uint32_t processorUid;
} Packed(1);

enum SubtableType : uint8_t {
  kLocalApic = 0,
  kIoApic = 1,
  kInterruptOverride = 2,
  kLocalX2Apic = 9,
};

constexpr uint32_t kMadtEnabled = 1 << 0;

// Polarity and trigger mode are two bits each, and zero means "the bus default" in both. Only
// explicit deviations are acted on, so the other values collapse into one.
constexpr uint16_t kIntiPolarityMask = 3;
constexpr uint16_t kIntiActiveLow = 3;
constexpr uint16_t kIntiTriggerMask = 0xc;
constexpr uint16_t kIntiLevel = 0xc;

// The FADT fields the kernel reads, by offset: the structure has grown several times and short
// tables end partway through, so a table not reaching past a field's end does not have it. The X_
// fields are ACPI 2.0's 64-bit versions, a generic address structure for the registers, and are
// used in place of the older fields when nonzero.
constexpr uint32_t kFadtFirmwareControl = 36;
constexpr uint32_t kFadtSciInterrupt = 46;
constexpr uint32_t kFadtPm1aControl = 64;
constexpr uint32_t kFadtPm1bControl = 68;
constexpr uint32_t kFadtExtendedFirmwareControl = 132;
constexpr uint32_t kFadtExtendedPm1aControl = 172;
constexpr uint32_t kFadtExtendedPm1bControl = 184;

// A generic address structure's address space byte for I/O ports, and the offset of its address.
constexpr uint8_t kAddressSpaceSystemIo = 1;
constexpr uint32_t kGenericAddressAddress = 4;

// MCFG: eight reserved bytes after the header, then one entry per range of buses, whose base
// address is where bus 0 of its segment would be even when its first bus is later.
struct McfgEntry {
  uint64_t base;
  uint16_t segment;
  uint8_t startBus;
  uint8_t endBus;
  uint32_t reserved;
} Packed(1);

static_assert(sizeof(McfgEntry) == 16);

constexpr uint32_t kMcfgEntries = sizeof(TableHeader) + 8;

// More ranges than a PC has; the rest are ignored, with a line saying so.
constexpr size_t kMaxConfigurationWindows = 8;

// IVRS: the header, the IVinfo word and eight reserved bytes, then the blocks, each starting with a
// type, flags and a length that covers the whole block.
constexpr uint32_t kIvrsInformation = sizeof(TableHeader);
constexpr uint32_t kIvrsBlocks = sizeof(TableHeader) + 12;
constexpr uint32_t kIvrsBlockHeader = 4;

enum IvrsBlockType : uint8_t {
  kIvhdLegacy = 0x10,
  kIvhdExtended = 0x11,
  kIvhdMixed = 0x40,
  kIvmdAll = 0x20,
  kIvmdSelect = 0x21,
  kIvmdRange = 0x22,
};

// An IVHD block's fields, by offset. Type 0x10 ends its header with the feature word; the later
// types add the extended feature register's copy and a reserved word.
constexpr uint32_t kIvhdRequester = 4;
constexpr uint32_t kIvhdCapabilityOffset = 6;
constexpr uint32_t kIvhdRegisters = 8;
constexpr uint32_t kIvhdSegment = 16;
constexpr uint32_t kIvhdInformation = 18;
constexpr uint32_t kIvhdAttributes = 20;
constexpr uint32_t kIvhdExtendedFeatures = 24;
constexpr uint32_t kIvhdLegacyHeader = 24;
constexpr uint32_t kIvhdExtendedHeader = 40;

// An IVMD block's fields. Its length is fixed.
constexpr uint32_t kIvmdRequester = 4;
constexpr uint32_t kIvmdLastRequester = 6;
constexpr uint32_t kIvmdStart = 16;
constexpr uint32_t kIvmdLength = 24;
constexpr uint32_t kIvmdSize = 32;

// IVHD device entries. A type's top two bits give its size: four bytes below 0x40, eight below
// 0x80. Above that the size is the type's own, and the ACPI device entry is the only one defined.
enum IvhdEntryType : uint8_t {
  kEntryPad = 0,
  kEntryAll = 1,
  kEntrySelect = 2,
  kEntryRangeStart = 3,
  kEntryRangeEnd = 4,
  kEntryAlias = 0x42,
  kEntryAliasRangeStart = 0x43,
  kEntryExtendedSelect = 0x46,
  kEntryExtendedRangeStart = 0x47,
  kEntrySpecial = 0x48,
  kEntryAcpiDevice = 0xf0,
};

// Every entry starts with its type, a requester and the settings byte. The eight-byte kinds put
// what else they say in the second word: an alias's or special device's source requester at
// offset 5, a special device's handle at 4 and variety at 7.
constexpr uint32_t kEntryRequester = 1;
constexpr uint32_t kEntrySettings = 3;
constexpr uint32_t kEntryExtended = 4;
constexpr uint32_t kEntryHandle = 4;
constexpr uint32_t kEntrySource = 5;
constexpr uint32_t kEntryVariety = 7;

// The ACPI device entry: two eight-byte IDs, then how its unique ID is given and its length, then
// the unique ID.
constexpr uint32_t kEntryHid = 4;
constexpr uint32_t kEntryCid = 12;
constexpr uint32_t kEntryUidFormat = 20;
constexpr uint32_t kEntryUidLength = 21;
constexpr uint32_t kEntryUid = 22;
constexpr uint8_t kUidInteger = 1;
constexpr uint8_t kUidString = 2;

// DMAR: the header, the address width less one, flags and ten reserved bytes, then the structures,
// each starting with a 16-bit type and a 16-bit length that covers the whole structure.
constexpr uint32_t kDmarAddressWidth = sizeof(TableHeader);
constexpr uint32_t kDmarFlags = sizeof(TableHeader) + 1;
constexpr uint32_t kDmarBlocks = sizeof(TableHeader) + 12;
constexpr uint32_t kDmarBlockHeader = 4;

enum DmarBlockType : uint16_t {
  kDmarUnit = 0,
  kDmarReserved = 1,
  kDmarCaches = 5,
};

// The structures' fields, by offset. All have flags at the same place and the segment at the same
// place; a unit's register window is a power of two of 4 KB pages.
constexpr uint32_t kDmarBlockFlags = 4;
constexpr uint32_t kDmarSegment = 6;
constexpr uint32_t kDmarUnitSize = 5;
constexpr uint32_t kDmarUnitRegisters = 8;
constexpr uint32_t kDmarUnitScopes = 16;
constexpr uint32_t kDmarReservedStart = 8;
constexpr uint32_t kDmarReservedLast = 16;
constexpr uint32_t kDmarReservedScopes = 24;
constexpr uint32_t kDmarCachesScopes = 8;
constexpr uint8_t kDmarEverythingElse = 1 << 0;
constexpr uint8_t kDmarCacheRequired = 1 << 0;

// A device scope: its type, its length, flags, an ID, the bus its path starts on, and the path.
constexpr uint32_t kDmarScopeId = 4;
constexpr uint32_t kDmarScopeBus = 5;
constexpr uint32_t kDmarScopePath = 6;

enum DmarScopeType : uint8_t {
  kDmarScopeFunction = 1,
  kDmarScopeBridge = 2,
  kDmarScopeIoApic = 3,
  kDmarScopeHpet = 4,
  kDmarScopeAcpiDevice = 5,
};

// PHAT: the header, then records, each starting with a type and a length that covers the whole
// record. A firmware health record names what it is about by a GUID, and where what follows is its
// own starts, from the record's start.
constexpr uint32_t kPhatRecordHeader = 5;
constexpr uint16_t kPhatHealthRecord = 1;
constexpr uint32_t kPhatHealthGuid = 8;
constexpr uint32_t kPhatHealthDataOffset = 24;
constexpr uint32_t kPhatHealthHeader = 28;

// The reset reason's GUID, 7A014CE2-F263-4B77-B88A-E6336B782C14, and its data: the sources firmware
// can tell apart, then the fields below, then how many vendor entries follow, each a GUID, a length
// that covers the whole entry and a revision before what it holds.
constexpr uint8_t kResetReasonGuid[16] = {0xe2, 0x4c, 0x01, 0x7a, 0x63, 0xf2, 0x77, 0x4b,
                                          0xb8, 0x8a, 0xe6, 0x33, 0x6b, 0x78, 0x2c, 0x14};
constexpr uint32_t kResetSource = 1;
constexpr uint32_t kResetReason = 3;
constexpr uint32_t kResetVendorCount = 4;
constexpr uint32_t kResetVendorEntries = 6;
constexpr uint32_t kVendorLength = 16;
constexpr uint32_t kVendorHeader = 20;

template <typename T> T readField(const uint8_t *record, uint32_t offset) {
  T value;
  memcpy(&value, record + offset, sizeof(T));
  return value;
}

// An ACPI ID field as text: up to `size` bytes, ending at the first zero. A byte that is not
// printable is shown as '?', so the text can go straight to the log.
void copyId(char *text, size_t capacity, const uint8_t *bytes, size_t size) {
  size_t used = 0;
  for (; (used < size) && (used + 1 < capacity) && bytes[used]; ++used) {
    auto c = static_cast<char>(bytes[used]);
    text[used] = ((c >= 0x20) && (c < 0x7f)) ? c : '?';
  }

  text[used] = 0;
}

// The size of the device entry at `record`, or zero for a type whose size is not known.
uint32_t entrySize(const uint8_t *record, uint32_t remaining) {
  auto type = record[0];
  if (type < 0x80) {
    return 4u << (type >> 6);
  }

  if ((type == kEntryAcpiDevice) && (remaining > kEntryUidLength)) {
    return kEntryUid + record[kEntryUidLength];
  }

  return 0;
}

bool checksums(const void *table, size_t length) {
  auto bytes = static_cast<const uint8_t *>(table);
  uint8_t sum = 0;
  for (size_t i = 0; i < length; ++i) {
    sum = static_cast<uint8_t>(sum + bytes[i]);
  }

  return sum == 0;
}

bool signatureIs(const char (&signature)[4], const char *wanted) {
  return memcmp(signature, wanted, sizeof(signature)) == 0;
}

// Maps a table whose length is in its own header, which means mapping twice: once to read the
// header, then the whole table. Returns null if the header fails its checksum or the length cannot
// hold a header.
const TableHeader *mapTable(physaddr_t address) {
  auto probe = static_cast<const TableHeader *>(
      mapIoSpace(address, sizeof(TableHeader), MemoryPermissions::kRead));
  auto length = probe->length;
  unmapIoSpace(const_cast<TableHeader *>(probe));

  if (length < sizeof(TableHeader)) {
    return nullptr;
  }

  auto table =
      static_cast<const TableHeader *>(mapIoSpace(address, length, MemoryPermissions::kRead));
  if (!checksums(table, length)) {
    DbgPrintf("A firmware table at %llx does not checksum",
              static_cast<unsigned long long>(address));
    unmapIoSpace(const_cast<TableHeader *>(table));

    return nullptr;
  }

  return table;
}

void unmapTable(const TableHeader *table) { unmapIoSpace(const_cast<TableHeader *>(table)); }

// Reads a FADT field if the table is long enough to contain it.
template <typename T> bool readFadtField(const TableHeader *fadt, uint32_t offset, T &value) {
  if (fadt->length < offset + sizeof(T)) {
    return false;
  }

  memcpy(&value, addPtr(fadt, offset), sizeof(T));

  return true;
}

// A PM1 control register: the X_ generic address if present, otherwise the 32-bit port field.
// False for a register in a space other than I/O, which a suspend does not write. Zero with true
// means absent.
bool readControlPort(const TableHeader *fadt, uint32_t legacy, uint32_t extended, uint16_t &port) {
  port = 0;

  uint8_t space = 0;
  uint64_t address = 0;
  if (readFadtField(fadt, extended, space) &&
      readFadtField(fadt, extended + kGenericAddressAddress, address) && address) {
    if ((space != kAddressSpaceSystemIo) || (address > 0xffff)) {
      return false;
    }

    port = static_cast<uint16_t>(address);
    return true;
  }

  uint32_t block = 0;
  if (readFadtField(fadt, legacy, block)) {
    if (block > 0xffff) {
      return false;
    }

    port = static_cast<uint16_t>(block);
  }

  return true;
}

void readFadt(const TableHeader *fadt, Tables &tables) {
  uint16_t sci = 0;
  if (readFadtField(fadt, kFadtSciInterrupt, sci)) {
    tables.hasSciInterrupt = true;
    tables.sciInterrupt = sci;
  }

  uint64_t facs = 0;
  if (!readFadtField(fadt, kFadtExtendedFirmwareControl, facs) || !facs) {
    uint32_t legacy = 0;
    if (readFadtField(fadt, kFadtFirmwareControl, legacy)) {
      facs = legacy;
    }
  }

  uint16_t pm1a = 0;
  uint16_t pm1b = 0;
  if (facs && readControlPort(fadt, kFadtPm1aControl, kFadtExtendedPm1aControl, pm1a) && pm1a &&
      readControlPort(fadt, kFadtPm1bControl, kFadtExtendedPm1bControl, pm1b)) {
    tables.hasSleepControl = true;
    tables.pm1aControlPort = pm1a;
    tables.pm1bControlPort = pm1b;
    tables.facs = facs;
  }
}

// These stay mapped for the life of the machine: madtEntries(), ivrsBlocks() and dmarBlocks()
// return ranges over them, and re-reading firmware memory for each query gains nothing.
const MadtHeader *Madt;
const TableHeader *Ivrs;
const TableHeader *Dmar;
Tables Read;
bool HasRead;

McfgEntry ConfigurationWindows[kMaxConfigurationWindows];
size_t ConfigurationWindowCount;

void readMcfg(const TableHeader *mcfg) {
  for (uint32_t offset = kMcfgEntries; offset + sizeof(McfgEntry) <= mcfg->length;
       offset += sizeof(McfgEntry)) {
    if (ConfigurationWindowCount == kMaxConfigurationWindows) {
      DbgPrintf("MCFG maps more bus ranges than the kernel keeps; ignoring the rest");
      return;
    }

    memcpy(&ConfigurationWindows[ConfigurationWindowCount++], addPtr(mcfg, offset),
           sizeof(McfgEntry));
  }
}

// Walks the root table's entries, keeping the ones the kernel needs. `stride` is 4 for an RSDT and
// 8 for an XSDT; entries are copied out because neither table aligns them.
void readRootTable(const TableHeader *root, size_t stride, Tables &tables) {
  for (uint32_t offset = sizeof(TableHeader); offset + stride <= root->length; offset += stride) {
    physaddr_t address = 0;
    memcpy(&address, addPtr(root, offset), stride);
    if (!address) {
      continue;
    }

    auto table = mapTable(address);
    if (!table) {
      continue;
    }

    if (signatureIs(table->signature, "APIC") && !Madt) {
      if (table->length < sizeof(MadtHeader)) {
        DbgPrintf("The MADT is shorter than its header");
        unmapTable(table);
        continue;
      }

      Madt = reinterpret_cast<const MadtHeader *>(table);
      tables.hasMadt = true;
      continue;
    }

    if (signatureIs(table->signature, "IVRS") && !Ivrs) {
      if (table->length < kIvrsBlocks) {
        DbgPrintf("IVRS is shorter than its header");
        unmapTable(table);
        continue;
      }

      Ivrs = table;
      tables.hasIvrs = true;
      memcpy(&tables.ivrsInformation, addPtr(table, kIvrsInformation),
             sizeof(tables.ivrsInformation));
      continue;
    }

    if (signatureIs(table->signature, "DMAR") && !Dmar) {
      if (table->length < kDmarBlocks) {
        DbgPrintf("DMAR is shorter than its header");
        unmapTable(table);
        continue;
      }

      Dmar = table;
      auto bytes = reinterpret_cast<const uint8_t *>(table);
      tables.hasDmar = true;
      tables.dmarAddressBits = bytes[kDmarAddressWidth] + 1u;
      tables.dmarFlags = bytes[kDmarFlags];
      continue;
    }

    if (signatureIs(table->signature, "FACP")) {
      readFadt(table, tables);
    } else if (signatureIs(table->signature, "PHAT") && !tables.hasResetReason) {
      tables.hasResetReason = decodeResetReason(reinterpret_cast<const uint8_t *>(table),
                                                table->length, tables.resetReason);
    } else if (signatureIs(table->signature, "MCFG") && !ConfigurationWindowCount) {
      readMcfg(table);
    }

    unmapTable(table);
  }
}
} // namespace

bool decodeResetReason(const uint8_t *table, uint32_t length, ResetReason &reason) {
  uint32_t size = 0;
  for (uint32_t offset = sizeof(TableHeader);
       (offset < length) && (length - offset >= kPhatRecordHeader); offset += size) {
    auto record = table + offset;
    size = readField<uint16_t>(record, 2);
    if ((size < kPhatRecordHeader) || (size > length - offset)) {
      return false;
    }
    if ((readField<uint16_t>(record, 0) != kPhatHealthRecord) || (size < kPhatHealthHeader) ||
        (memcmp(record + kPhatHealthGuid, kResetReasonGuid, sizeof(kResetReasonGuid)) != 0)) {
      continue;
    }

    auto start = readField<uint32_t>(record, kPhatHealthDataOffset);
    if ((start < kPhatHealthHeader) || (start > size) || (size - start < kResetVendorEntries)) {
      return false;
    }

    auto data = record + start;
    reason = {};
    reason.source = data[kResetSource];
    reason.reason = data[kResetReason];

    auto remaining = size - start - kResetVendorEntries;
    if (readField<uint16_t>(data, kResetVendorCount) && (remaining >= kVendorHeader)) {
      auto vendor = data + kResetVendorEntries;
      uint32_t entry = readField<uint16_t>(vendor, kVendorLength);
      if ((entry >= kVendorHeader) && (entry <= remaining)) {
        reason.vendorSize =
            static_cast<uint8_t>(std::min<uint32_t>(entry - kVendorHeader, sizeof(reason.vendor)));
        memcpy(reason.vendor, vendor + kVendorHeader, reason.vendorSize);
      }
    }
    return true;
  }

  return false;
}

bool decodeIvhdEntry(const uint8_t *records, uint32_t length, uint32_t &offset, uint32_t &next,
                     IvhdEntry &entry) {
  while (offset < length) {
    auto record = records + offset;
    auto size = entrySize(record, length - offset);
    if (!size || (size > length - offset)) {
      return false;
    }

    auto type = record[0];
    entry = {};
    entry.first = entry.last = entry.source = readField<Requester>(record, kEntryRequester);
    entry.settings = record[kEntrySettings];
    next = offset + size;

    switch (type) {
    case kEntryAll:
      entry.kind = IvhdEntry::Kind::kAll;
      entry.first = 0;
      entry.last = 0xffff;
      return true;

    case kEntrySelect:
    case kEntryExtendedSelect:
    case kEntryAlias:
    case kEntryRangeStart:
    case kEntryExtendedRangeStart:
    case kEntryAliasRangeStart: {
      auto alias = (type == kEntryAlias) || (type == kEntryAliasRangeStart);
      entry.kind = alias ? IvhdEntry::Kind::kAlias : IvhdEntry::Kind::kRequesters;
      if (alias) {
        entry.source = readField<Requester>(record, kEntrySource);
      } else if ((type == kEntryExtendedSelect) || (type == kEntryExtendedRangeStart)) {
        entry.extendedSettings = readField<uint32_t>(record, kEntryExtended);
      }

      // A range's start is followed by its end, which carries the last requester and nothing
      // else.
      if ((type == kEntryRangeStart) || (type == kEntryExtendedRangeStart) ||
          (type == kEntryAliasRangeStart)) {
        if ((length - next < 4) || (records[next] != kEntryRangeEnd)) {
          return false;
        }

        entry.last = readField<Requester>(records + next, kEntryRequester);
        next += 4;
      }

      return true;
    }

    case kEntrySpecial:
      entry.kind = IvhdEntry::Kind::kSpecial;
      entry.handle = record[kEntryHandle];
      entry.source = readField<Requester>(record, kEntrySource);
      entry.first = entry.last = entry.source;
      entry.variety = record[kEntryVariety];
      return true;

    case kEntryAcpiDevice: {
      entry.kind = IvhdEntry::Kind::kAcpiDevice;
      copyId(entry.hid, sizeof(entry.hid), record + kEntryHid, 8);
      copyId(entry.cid, sizeof(entry.cid), record + kEntryCid, 8);

      auto uidLength = record[kEntryUidLength];
      if (record[kEntryUidFormat] == kUidString) {
        copyId(entry.uid, sizeof(entry.uid), record + kEntryUid, uidLength);
      } else if ((record[kEntryUidFormat] == kUidInteger) && (uidLength <= sizeof(uint64_t))) {
        uint64_t uid = 0;
        memcpy(&uid, record + kEntryUid, uidLength);
        snprintf(entry.uid, sizeof(entry.uid), "%llu", static_cast<unsigned long long>(uid));
      }

      return true;
    }

    // Padding, an end of range without its start, and kinds not defined.
    default:
      offset = next;
      break;
    }
  }

  return false;
}

bool decodeIvrsBlock(const uint8_t *records, uint32_t length, uint32_t &offset, uint32_t &next,
                     IvrsBlock &block) {
  while (offset + kIvrsBlockHeader <= length) {
    auto record = records + offset;
    auto size = readField<uint16_t>(record, 2);
    if ((size < kIvrsBlockHeader) || (size > length - offset)) {
      return false;
    }

    next = offset + size;
    block = {};

    switch (record[0]) {
    case kIvhdLegacy:
    case kIvhdExtended:
    case kIvhdMixed: {
      auto header = (record[0] == kIvhdLegacy) ? kIvhdLegacyHeader : kIvhdExtendedHeader;
      if (size < header) {
        return false;
      }

      auto &unit = block.hardware;
      block.kind = IvrsBlock::Kind::kHardware;
      unit.type = record[0];
      unit.flags = record[1];
      unit.requester = readField<Requester>(record, kIvhdRequester);
      unit.capabilityOffset = readField<uint16_t>(record, kIvhdCapabilityOffset);
      unit.registers = readField<uint64_t>(record, kIvhdRegisters);
      unit.segment = readField<uint16_t>(record, kIvhdSegment);
      unit.information = readField<uint16_t>(record, kIvhdInformation);
      unit.attributes = readField<uint32_t>(record, kIvhdAttributes);
      if (record[0] != kIvhdLegacy) {
        unit.extendedFeatures = readField<uint64_t>(record, kIvhdExtendedFeatures);
      }

      unit.entries = IvhdEntryRange(record + header, size - header);
      return true;
    }

    case kIvmdAll:
    case kIvmdSelect:
    case kIvmdRange: {
      if (size < kIvmdSize) {
        return false;
      }

      auto &range = block.memory;
      block.kind = IvrsBlock::Kind::kMemory;
      range.type = record[0];
      range.flags = record[1];
      range.first = readField<Requester>(record, kIvmdRequester);
      range.last = range.first;
      if (record[0] == kIvmdAll) {
        range.first = 0;
        range.last = 0xffff;
      } else if (record[0] == kIvmdRange) {
        range.last = readField<Requester>(record, kIvmdLastRequester);
      }

      range.start = readField<uint64_t>(record, kIvmdStart);
      range.length = readField<uint64_t>(record, kIvmdLength);
      return true;
    }

    default:
      offset = next;
      break;
    }
  }

  return false;
}

IvrsRange ivrsBlocks() {
  if (!Ivrs) {
    return IvrsRange();
  }

  return IvrsRange(reinterpret_cast<const uint8_t *>(Ivrs) + kIvrsBlocks,
                   Ivrs->length - kIvrsBlocks);
}

bool decodeDmarScope(const uint8_t *records, uint32_t length, uint32_t &offset, uint32_t &next,
                     DmarScope &scope) {
  while ((offset < length) && (length - offset >= kDmarScopePath)) {
    auto record = records + offset;
    uint32_t size = record[1];
    if ((size < kDmarScopePath) || (size > length - offset)) {
      return false;
    }

    next = offset + size;
    scope = {};
    scope.id = record[kDmarScopeId];
    scope.bus = record[kDmarScopeBus];
    scope.hops = static_cast<uint8_t>((size - kDmarScopePath) / 2);
    scope.path = record + kDmarScopePath;

    auto known = scope.hops != 0;
    switch (record[0]) {
    case kDmarScopeFunction:
      scope.kind = DmarScope::Kind::kFunction;
      break;
    case kDmarScopeBridge:
      scope.kind = DmarScope::Kind::kBridge;
      break;
    case kDmarScopeIoApic:
      scope.kind = DmarScope::Kind::kIoApic;
      break;
    case kDmarScopeHpet:
      scope.kind = DmarScope::Kind::kHpet;
      break;
    case kDmarScopeAcpiDevice:
      scope.kind = DmarScope::Kind::kAcpiDevice;
      break;
    default:
      known = false;
      break;
    }

    if (known) {
      return true;
    }
    offset = next;
  }

  return false;
}

bool decodeDmarBlock(const uint8_t *records, uint32_t length, uint32_t &offset, uint32_t &next,
                     DmarBlock &block) {
  while ((offset < length) && (length - offset >= kDmarBlockHeader)) {
    auto record = records + offset;
    uint32_t size = readField<uint16_t>(record, 2);
    if ((size < kDmarBlockHeader) || (size > length - offset)) {
      return false;
    }

    next = offset + size;
    block = {};

    uint32_t scopes = 0;
    switch (readField<uint16_t>(record, 0)) {
    case kDmarUnit:
      block.kind = DmarBlock::Kind::kUnit;
      scopes = kDmarUnitScopes;
      break;
    case kDmarReserved:
      block.kind = DmarBlock::Kind::kReserved;
      scopes = kDmarReservedScopes;
      break;
    case kDmarCaches:
      block.kind = DmarBlock::Kind::kCaches;
      scopes = kDmarCachesScopes;
      break;
    default:
      offset = next;
      continue;
    }

    if (size < scopes) {
      return false;
    }

    block.segment = readField<uint16_t>(record, kDmarSegment);
    block.scopes = DmarScopeRange(record + scopes, size - scopes);
    if (block.kind == DmarBlock::Kind::kUnit) {
      block.registers = readField<uint64_t>(record, kDmarUnitRegisters);
      block.registersSize = uint64_t{0x1000} << (record[kDmarUnitSize] & 0xf);
      block.everythingElse = (record[kDmarBlockFlags] & kDmarEverythingElse) != 0;
    } else if (block.kind == DmarBlock::Kind::kReserved) {
      block.start = readField<uint64_t>(record, kDmarReservedStart);
      block.last = readField<uint64_t>(record, kDmarReservedLast);
    } else {
      block.cacheRequired = (record[kDmarBlockFlags] & kDmarCacheRequired) != 0;
    }
    return true;
  }

  return false;
}

DmarRange dmarBlocks() {
  if (!Dmar) {
    return DmarRange();
  }

  return DmarRange(reinterpret_cast<const uint8_t *>(Dmar) + kDmarBlocks,
                   Dmar->length - kDmarBlocks);
}

bool configurationAddress(uint16_t segment, uint8_t bus, uint8_t device, uint8_t function,
                          physaddr_t &address) {
  for (size_t i = 0; i < ConfigurationWindowCount; ++i) {
    const auto &window = ConfigurationWindows[i];
    if ((window.segment == segment) && (bus >= window.startBus) && (bus <= window.endBus)) {
      address = window.base + (physaddr_t{bus} << 20) + (physaddr_t{device} << 15) +
                (physaddr_t{function} << 12);
      return true;
    }
  }

  return false;
}

MadtIterator &MadtIterator::operator++() {
  offset_ += reinterpret_cast<const SubtableHeader *>(table_ + offset_)->length;
  decode();

  return *this;
}

void MadtIterator::decode() {
  while (offset_ < length_) {
    if (offset_ + sizeof(SubtableHeader) > length_) {
      break;
    }

    auto subheader = reinterpret_cast<const SubtableHeader *>(table_ + offset_);
    if ((subheader->length < sizeof(SubtableHeader)) || (offset_ + subheader->length > length_)) {
      break;
    }

    switch (subheader->type) {
    case kLocalApic: {
      if (subheader->length < sizeof(MadtLocalApic)) {
        break;
      }

      auto lapic = reinterpret_cast<const MadtLocalApic *>(subheader);
      entry_.kind = MadtEntry::Kind::kProcessor;
      entry_.processor = {.apicId = lapic->apicId,
                          .processorId = lapic->processorId,
                          .enabled = (lapic->flags & kMadtEnabled) != 0};

      return;
    }

    case kLocalX2Apic: {
      if (subheader->length < sizeof(MadtLocalX2Apic)) {
        break;
      }

      // ACPI asks for a processor whose ID fits in eight bits to be a Local APIC entry, and
      // firmware that publishes both kinds repeats such processors as x2APIC entries, expecting one
      // to be ignored. Other firmware publishes only x2APIC entries whatever the IDs, as the Dell
      // XPS 13 DX13260's does. So, as Linux does, an x2APIC entry with an eight-bit ID is taken for
      // a duplicate only in a table that has Local APIC entries, and no processor is started twice.
      auto x2apic = reinterpret_cast<const MadtLocalX2Apic *>(subheader);
      if ((x2apic->apicId < 0xff) && localApicEntries_) {
        break;
      }

      entry_.kind = MadtEntry::Kind::kProcessor;
      entry_.processor = {.apicId = x2apic->apicId,
                          .processorId = x2apic->processorUid,
                          .enabled = (x2apic->flags & kMadtEnabled) != 0};

      return;
    }

    case kIoApic: {
      if (subheader->length < sizeof(MadtIoApicEntry)) {
        break;
      }

      auto ioapic = reinterpret_cast<const MadtIoApicEntry *>(subheader);
      entry_.kind = MadtEntry::Kind::kIoApic;
      entry_.ioApic = {
          .address = ioapic->address, .irqBase = ioapic->globalIrqBase, .id = ioapic->id};

      return;
    }

    case kInterruptOverride: {
      if (subheader->length < sizeof(MadtOverride)) {
        break;
      }

      auto redirect = reinterpret_cast<const MadtOverride *>(subheader);
      entry_.kind = MadtEntry::Kind::kInterruptOverride;
      entry_.interruptOverride = {.source = redirect->sourceIrq,
                                  .globalIrq = redirect->globalIrq,
                                  .activeLow =
                                      (redirect->intiFlags & kIntiPolarityMask) == kIntiActiveLow,
                                  .level = (redirect->intiFlags & kIntiTriggerMask) == kIntiLevel,
                                  .polarityStated = (redirect->intiFlags & kIntiPolarityMask) != 0,
                                  .triggerStated = (redirect->intiFlags & kIntiTriggerMask) != 0};

      return;
    }

    default:
      break;
    }

    offset_ += subheader->length;
  }

  offset_ = length_;
}

MadtIterator MadtRange::begin() const {
  MadtIterator iterator(table_, length_, table_ ? sizeof(MadtHeader) : 0);

  // Whether any subtable is a Local APIC entry, which decides how x2APIC entries are read. Walked
  // with decode's bounds, so a table it would stop in is scanned no further.
  for (uint32_t offset = iterator.offset_; offset + sizeof(SubtableHeader) <= length_;) {
    auto subheader = reinterpret_cast<const SubtableHeader *>(table_ + offset);
    if ((subheader->length < sizeof(SubtableHeader)) || (offset + subheader->length > length_)) {
      break;
    }

    if ((subheader->type == kLocalApic) && (subheader->length >= sizeof(MadtLocalApic))) {
      iterator.localApicEntries_ = true;
      break;
    }

    offset += subheader->length;
  }

  iterator.decode();
  return iterator;
}

MadtRange madtEntries() {
  if (!Madt) {
    return MadtRange();
  }

  return MadtRange(reinterpret_cast<const uint8_t *>(Madt), Madt->header.length);
}

const Tables &readTables() {
  if (HasRead) {
    return Read;
  }

  HasRead = true;

  auto rsdp = acpiRootPointer();
  if (!rsdp) {
    DbgPrintf("No ACPI root pointer");

    return Read;
  }

  auto root = static_cast<const RootPointer *>(
      mapIoSpace(rsdp, sizeof(RootPointer), MemoryPermissions::kRead));

  physaddr_t rootTable = 0;
  size_t stride = 0;
  if (memcmp(root->signature, "RSD PTR ", sizeof(root->signature)) != 0) {
    DbgPrintf("No valid ACPI root pointer at %llx", static_cast<unsigned long long>(rsdp));
  } else if (!checksums(root, kRootPointerLegacySize)) {
    DbgPrintf("The ACPI root pointer does not checksum");
  } else if ((root->revision >= 2) && checksums(root, root->length) && root->xsdtAddress) {
    rootTable = root->xsdtAddress;
    stride = sizeof(uint64_t);
  } else if (root->rsdtAddress) {
    rootTable = root->rsdtAddress;
    stride = sizeof(uint32_t);
  }

  unmapIoSpace(const_cast<RootPointer *>(root));
  if (!rootTable) {
    DbgPrintf("The ACPI root pointer has no root table");

    return Read;
  }

  auto table = mapTable(rootTable);
  if (!table) {
    return Read;
  }

  Read.valid = true;
  readRootTable(table, stride, Read);
  unmapTable(table);

  if (Read.hasSciInterrupt) {
    DbgPrintf("ACPI SCI is interrupt %llu", static_cast<unsigned long long>(Read.sciInterrupt));
  }

  return Read;
}
} // namespace desktop::kernel::boot::firmware

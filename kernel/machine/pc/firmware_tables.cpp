/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Fixed-format firmware tables
 *   Desktop Kernel Core Component
 **********************************************************/
#include "boot_int.h"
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

// The MADT stays mapped for the life of the machine: madtEntries() returns a range over it, and
// re-reading firmware memory for each query gains nothing.
const MadtHeader *Madt;
Tables Read;
bool HasRead;

// Walks the root table's entries, keeping the two the kernel needs. `stride` is 4 for an RSDT and 8
// for an XSDT; entries are copied out because neither table aligns them.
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

    if (signatureIs(table->signature, "FACP")) {
      readFadt(table, tables);
    }

    unmapTable(table);
  }
}
} // namespace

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

      // An x2APIC entry duplicates a Local APIC entry whenever the ID fits in eight bits, and
      // firmware that publishes both expects one to be ignored. Only IDs that could not have been
      // described the other way are reported, so no processor is started twice.
      auto x2apic = reinterpret_cast<const MadtLocalX2Apic *>(subheader);
      if (x2apic->apicId < 0xff) {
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
      entry_.ioApic = {.address = ioapic->address, .irqBase = ioapic->globalIrqBase};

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
                                  .level = (redirect->intiFlags & kIntiTriggerMask) == kIntiLevel};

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

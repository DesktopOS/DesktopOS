/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Firmware table decoding self tests
 *   Desktop Kernel Core Component
 **********************************************************/
#include <cstring>
#include <kernel/processor.h>
#include <machine/firmware_tables.h>

#ifdef DBG

namespace desktop::kernel::boot::firmware {
namespace {

// An MADT assembled one subtable at a time after a zeroed header, which the iterator does not read:
// the checksum is readTables' concern.
class TestMadt {
public:
  // A Local APIC entry: processor ID, APIC ID, flags.
  void localApic(uint8_t processorId, uint8_t apicId) {
    uint8_t entry[8] = {0, 8, processorId, apicId, 1, 0, 0, 0};
    append(entry, sizeof(entry));
  }

  // A Local x2APIC entry: reserved, APIC ID, flags, processor UID.
  void localX2Apic(uint32_t apicId, uint32_t uid) {
    uint8_t entry[16] = {9, 16};
    uint32_t enabled = 1;
    memcpy(entry + 4, &apicId, sizeof(apicId));
    memcpy(entry + 8, &enabled, sizeof(enabled));
    memcpy(entry + 12, &uid, sizeof(uid));
    append(entry, sizeof(entry));
  }

  // A Local x2APIC NMI entry, which the iterator skips.
  void localX2ApicNmi() {
    uint8_t entry[12] = {0x0a, 12, 0x05, 0, 0xff, 0xff, 0xff, 0xff, 1};
    append(entry, sizeof(entry));
  }

  // The processors the MADT describes, as APIC ID and processor ID pairs, and how many.
  unsigned processors(MadtProcessor *into, unsigned most) const {
    unsigned count = 0;
    for (const auto &entry : MadtRange(bytes_, length_)) {
      if (entry.kind != MadtEntry::Kind::kProcessor) {
        continue;
      }

      if (count < most) {
        into[count] = entry.processor;
      }
      ++count;
    }

    return count;
  }

private:
  void append(const uint8_t *entry, uint32_t length) {
    if (length_ + length > sizeof(bytes_)) {
      panic("The MADT self test's table is too small");
    }

    memcpy(bytes_ + length_, entry, length);
    length_ += length;
  }

  // Room for a 44-byte header and a dozen subtables.
  uint8_t bytes_[256] = {};
  uint32_t length_ = 44;
};
} // namespace

// Checks both ways firmware describes processors with eight-bit IDs: as x2APIC entries alone, as
// the Dell XPS 13 DX13260's MADT does, and as Local APIC entries that x2APIC entries repeat.
void madtSelfTest() {
  MadtProcessor found[8];

  // The XPS 13's table: x2APIC entries only, then an NMI entry.
  constexpr uint32_t kXpsIds[] = {0x00, 0x08, 0x40, 0x42, 0x44, 0x46};
  TestMadt xps;
  for (uint32_t uid = 0; uid < 6; ++uid) {
    xps.localX2Apic(kXpsIds[uid], uid);
  }
  xps.localX2ApicNmi();

  if (xps.processors(found, 8) != 6) {
    panic("An MADT of x2APIC entries alone did not give each of its six processors");
  }

  for (uint32_t uid = 0; uid < 6; ++uid) {
    if ((found[uid].apicId != kXpsIds[uid]) || (found[uid].processorId != uid) ||
        !found[uid].enabled) {
      panic("An MADT x2APIC entry decoded wrongly");
    }
  }

  // Both kinds: the x2APIC entries repeating IDs 0 and 1 are skipped, the one beyond eight bits
  // is not.
  TestMadt both;
  both.localApic(0, 0);
  both.localApic(1, 1);
  both.localX2Apic(0, 0);
  both.localX2Apic(1, 1);
  both.localX2Apic(0x100, 2);

  if (both.processors(found, 8) != 3) {
    panic("An MADT with Local APIC entries started a processor twice or missed one");
  }

  if ((found[0].apicId != 0) || (found[1].apicId != 1) || (found[2].apicId != 0x100)) {
    panic("An MADT with both kinds of entry gave the wrong processors");
  }
}

// Checks the reset reason is found in a PHAT laid out as the Dell XPS 13 DX13260's, after a record
// of another kind, and that a table cut short or without one gives none.
void phatSelfTest() {
  constexpr uint32_t kHeader = 36;
  constexpr uint32_t kOther = 12;
  constexpr uint32_t kData = 0x74;
  constexpr uint32_t kRecord = kData + 42;
  constexpr uint32_t kLength = kHeader + kOther + kRecord;
  uint8_t table[kLength] = {};

  // Another vendor's record, which is skipped.
  auto other = table + kHeader;
  other[1] = 0x20;
  other[2] = kOther;

  // The health record: its type, length, GUID and where its data starts.
  constexpr uint8_t kGuid[16] = {0xe2, 0x4c, 0x01, 0x7a, 0x63, 0xf2, 0x77, 0x4b,
                                 0xb8, 0x8a, 0xe6, 0x33, 0x6b, 0x78, 0x2c, 0x14};
  auto record = other + kOther;
  record[0] = 1;
  record[2] = kRecord;
  record[4] = 1;
  memcpy(record + 8, kGuid, sizeof(kGuid));
  record[24] = kData;

  // Three sources supported, the unknown one, a warm reset, and one vendor entry of 16 bytes.
  constexpr uint8_t kReset[42] = {0x07, 0x01, 0x00, 0x03, 0x01, 0x00, 0xbf, 0x01, 0x86, 0x80, 0xb2,
                                  0x44, 0x67, 0x4d, 0x9b, 0x27, 0xcc, 0xa2, 0x64, 0x22, 0x85, 0xad,
                                  0x24, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                  0x00, 0x02, 0x00, 0x00, 0x00, 0x38, 0x1a, 0xa0, 0xd8};
  memcpy(record + kData, kReset, sizeof(kReset));

  ResetReason reason{};
  if (!decodeResetReason(table, kLength, reason)) {
    panic("A PHAT's reset reason was not found");
  }
  if ((reason.source != 1) || (reason.reason != 3) || (reason.vendorSize != 16) ||
      (memcmp(reason.vendor, kReset + 26, 16) != 0)) {
    panic("A PHAT's reset reason decoded wrongly");
  }

  // A vendor entry longer than the record is left out, and the rest still read.
  record[kData + 22] = 0xff;
  if (!decodeResetReason(table, kLength, reason) || reason.vendorSize || (reason.reason != 3)) {
    panic("A PHAT vendor entry past its record was read");
  }

  if (decodeResetReason(table, kLength - 1, reason)) {
    panic("A PHAT record past its table was read");
  }

  record[25] = 1;
  if (decodeResetReason(table, kLength, reason)) {
    panic("A PHAT record's data past the record was read");
  }

  if (decodeResetReason(table, kHeader + kOther, reason) ||
      decodeResetReason(table, kHeader, reason)) {
    panic("A PHAT without a reset reason gave one");
  }
}

// Checks DMAR's structures against the Dell XPS 13 DX13260's own: a unit for the graphics, one for
// three other functions, one for everything else with the I/O APIC and HPET, the devices that need
// address translation caches, and a structure of a kind the walk skips. Then that a reserved range
// is found, and that a table cut short stops the walk.
void dmarSelfTest() {
  constexpr uint8_t kXps[] = {
      // clang-format off
      0, 0, 24, 0, 0, 4, 0, 0, 0x00, 0x00, 0x80, 0xfc, 0, 0, 0, 0,
      1, 8, 0, 0, 0, 0, 0x02, 0,
      0, 0, 40, 0, 0, 4, 0, 0, 0x00, 0x00, 0x81, 0xfc, 0, 0, 0, 0,
      1, 8, 0, 0, 0, 0, 0x04, 0,
      1, 8, 0, 0, 0, 0, 0x0a, 0,
      1, 8, 0, 0, 0, 0, 0x0b, 0,
      0, 0, 32, 0, 1, 4, 0, 0, 0x00, 0x00, 0x82, 0xfc, 0, 0, 0, 0,
      3, 8, 0, 0, 2, 0, 0x1e, 7,
      4, 8, 0, 0, 0, 0, 0x1e, 6,
      5, 0, 24, 0, 1, 0, 0, 0,
      1, 8, 0, 0, 0, 0, 0x02, 0,
      1, 8, 0, 0, 0, 0, 0x0b, 0,
      6, 0, 24, 0, 0, 0, 0, 0,
      1, 8, 0x1f, 0, 0, 0, 0x02, 0,
      1, 8, 0x1c, 0, 0, 0, 0x0b, 0,
      // clang-format on
  };
  static_assert(sizeof(kXps) == 192 - 48);

  unsigned units = 0;
  unsigned functions = 0;
  unsigned caches = 0;
  auto ioApic = false;
  auto hpet = false;
  for (const auto &block : DmarRange(kXps, sizeof(kXps))) {
    if (block.kind == DmarBlock::Kind::kCaches) {
      caches += block.cacheRequired ? 1 : 0;
      continue;
    }
    if ((block.kind != DmarBlock::Kind::kUnit) ||
        (block.registers != 0xfc800000 + units * 0x10000) || (block.registersSize != 0x10000) ||
        (block.everythingElse != (units == 2))) {
      panic("A DMAR unit decoded wrongly");
    }

    ++units;
    for (const auto &scope : block.scopes) {
      if (scope.bus || (scope.hops != 1)) {
        panic("A DMAR device scope's path decoded wrongly");
      }
      functions += (scope.kind == DmarScope::Kind::kFunction) ? 1 : 0;
      ioApic |= (scope.kind == DmarScope::Kind::kIoApic) && (scope.id == 2) &&
                (scope.path[0] == 0x1e) && (scope.path[1] == 7);
      hpet |= (scope.kind == DmarScope::Kind::kHpet) && (scope.path[1] == 6);
    }
  }
  if ((units != 3) || (functions != 4) || (caches != 1) || !ioApic || !hpet) {
    panic("A DMAR's units or the devices they name were missed");
  }

  // A range two hops from its bus, then the same table a byte short.
  constexpr uint8_t kRange[] = {
      // clang-format off
      1, 0, 34, 0, 0, 0, 1, 0,
      0x00, 0x00, 0x00, 0x7c, 0, 0, 0, 0,
      0xff, 0xff, 0xff, 0x7f, 0, 0, 0, 0,
      1, 10, 0, 0, 0, 3, 0x1c, 0, 0, 1,
      // clang-format on
  };
  constexpr uint32_t kRangeLength = sizeof(kRange);
  auto found = 0;
  for (const auto &block : DmarRange(kRange, kRangeLength)) {
    for (const auto &scope : block.scopes) {
      found += ((block.kind == DmarBlock::Kind::kReserved) && (block.segment == 1) &&
                (block.start == 0x7c000000) && (block.last == 0x7fffffff) && (scope.bus == 3) &&
                (scope.hops == 2))
                   ? 1
                   : 0;
    }
  }
  if (found != 1) {
    panic("A DMAR reserved range decoded wrongly");
  }

  for (const auto &block : DmarRange(kRange, kRangeLength - 1)) {
    (void)block;
    panic("A DMAR structure past its table was read");
  }
}
} // namespace desktop::kernel::boot::firmware

#endif

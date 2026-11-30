/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   MADT decoding self test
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
} // namespace desktop::kernel::boot::firmware

#endif

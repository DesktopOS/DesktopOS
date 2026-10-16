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
// with no namespace or AML interpreter: the MADT lists processors and interrupt controllers, and
// the FADT gives the line the firmware raises its events on and the registers a suspend writes.
// Everything else ACPI describes, including power-off and restart (which need the interpreter),
// belongs to the Acpi service, which runs ACPICA in user space.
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
};

// A legacy line the firmware wired somewhere other than its number suggests, and its idle polarity
// and trigger. Stored as the table states them rather than as the controller is programmed, since
// the two disagree about polarity.
struct MadtInterruptOverride {
  uint32_t source;
  uint32_t globalIrq;
  bool activeLow;
  bool level;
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
};

// Reads the tables once. Later calls return the first result without touching firmware memory, so
// use this to get the FADT after boot.
const Tables &readTables();

// The MADT's subtables, empty if there is no MADT. Valid for the life of the machine: the table
// stays mapped after readTables() returns, rather than being re-read on every query.
MadtRange madtEntries();
} // namespace desktop::kernel::boot::firmware

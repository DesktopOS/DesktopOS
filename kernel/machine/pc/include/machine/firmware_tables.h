/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Fixed-format firmware tables
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>
#include <kernel/memory.h>

// What the kernel has to know about the machine before user space exists, read straight out of the
// ACPI tables by walking fixed-format records. No namespace, no AML, no interpreter: the MADT says
// which processors and interrupt controllers there are, and the FADT says which line the firmware
// raises its own events on and how to reset the machine. Everything else ACPI describes belongs to
// the Acpi service, which owns ACPICA in user space.
//
// Nothing here allocates or takes a lock, and a table that does not checksum is treated as a table
// that is not there. Readable only after the memory manager can map I/O space.
namespace desktop::kernel::boot::firmware {

// How long the root pointer is, for a caller that has to say how much of it to hand over. The ACPI
// 2.0 structure; the 1.0 one stops at twenty bytes and is covered by it.
inline constexpr size_t kRootPointerSize = 36;

// One address as ACPI writes them: a space, a width and a number that means different things in
// each space. Only the reset register uses one here, which is either in system memory or in I/O
// space and has never in practice been anywhere else.
struct GenericAddress {
  uint8_t spaceId;
  uint8_t bitWidth;
  uint8_t bitOffset;
  uint8_t accessWidth;
  uint64_t address;
} Packed(1);

inline constexpr uint8_t kAddressSpaceSystemMemory = 0;
inline constexpr uint8_t kAddressSpaceSystemIo = 1;

struct MadtProcessor {
  // The number the local interrupt controller answers to, which is what startProcessor takes. Wide
  // enough for an x2APIC identifier, so a machine with more than 254 processors is describable.
  uint32_t apicId;
  uint32_t processorId;

  // Firmware describing a socket it has nothing plugged into, or a processor the user disabled.
  bool enabled;
};

struct MadtIoApic {
  physaddr_t address;
  uint32_t irqBase;
};

// A legacy line the firmware wired somewhere other than where its number says, and how it idles.
// Both deviations are stated the way the table states them rather than the way the controller is
// programmed, because the two disagree about polarity.
struct MadtInterruptOverride {
  uint32_t source;
  uint32_t globalIrq;
  bool activeLow;
  bool level;
};

// One MADT subtable the kernel acts on. Kinds it does not act on -- NMI sources, platform
// interrupts, everything the interrupt model does not reach -- are stepped over while iterating
// rather than reported, so there is no unknown kind to handle here and nothing to log about one.
struct MadtEntry {
  enum class Kind { kProcessor, kIoApic, kInterruptOverride };

  Kind kind;
  union {
    MadtProcessor processor;
    MadtIoApic ioApic;
    MadtInterruptOverride interruptOverride;
  };
};

// Steps over the MADT's subtables, decoding the three kinds above. A subtable whose length is zero
// or which reaches past the table's own end ends the walk: the rest of a table that has already
// contradicted itself is not worth trusting.
class MadtIterator {
public:
  const MadtEntry &operator*() const { return entry_; }
  MadtIterator &operator++();
  bool operator==(const MadtIterator &other) const { return offset_ == other.offset_; }

private:
  friend class MadtRange;
  MadtIterator(const uint8_t *table, uint32_t length, uint32_t offset)
      : table_(table), length_(length), offset_(offset) {}

  // Decodes from offset_ onwards, advancing past kinds that are not reported. Leaves offset_ at
  // length_ when there is nothing left, which is what compares equal to end().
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

// What the tables said. Every field is separately optional, because a machine that publishes an
// MADT need not publish anything else and a short FADT stops before its later fields exist.
struct Tables {
  // An RSDP was found, it checksummed, and its root table listed something. False leaves every
  // field below at its default and means this machine describes itself some other way or not at
  // all -- there is no partial success to act on.
  bool valid = false;

  bool hasMadt = false;

  bool hasSciInterrupt = false;
  uint32_t sciInterrupt = 0;

  // The register the panic path writes to restart the machine, when the FADT both carries one and
  // sets the flag saying it works. Without it a panicked machine has nothing to do but stop.
  bool hasResetRegister = false;
  GenericAddress resetRegister = {};
  uint8_t resetValue = 0;
};

// Reads the tables, once. Later calls answer the first call's result without touching firmware
// memory again, so this is what anything wanting the FADT after boot should call.
const Tables &readTables();

// The MADT's subtables, empty when there is no MADT. Valid for the life of the machine: the table
// stays mapped after readTables() returns, because the alternative is re-reading firmware memory
// every time somebody asks what processors there are.
MadtRange madtEntries();
} // namespace desktop::kernel::boot::firmware

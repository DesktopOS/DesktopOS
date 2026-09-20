/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Fixed-format tables beside the namespace
 *   Desktop ACPI Service
 **********************************************************/
#include "acpi_int.h"
#include "acpica.h"
#include <base/log.h>
#include <vector>

namespace desktop::acpi {
namespace {
// One MCFG entry: where a segment's configuration space is mapped, and which buses of it that
// window covers. Read once, because AcpiOsReadPciConfiguration is called for every field of every
// PCI_Config region and walking the table each time would be walking it thousands of times.
struct Window {
  uint64_t address;
  uint16_t segment;
  uint8_t firstBus;
  uint8_t lastBus;
};

std::vector<Window> Windows;
bool Read;

// One MADT interrupt source override: a legacy line the firmware wired somewhere other than where
// its number says, and how it idles there.
struct Override {
  uint32_t source;
  uint32_t global;
  bool level;
  bool activeLow;
};

std::vector<Override> Overrides;
bool ReadMadt;

void readMadt() {
  ReadMadt = true;

  ACPI_TABLE_HEADER *table = nullptr;
  char signature[] = ACPI_SIG_MADT;
  if (ACPI_FAILURE(AcpiGetTable(signature, 1, &table))) {
    return;
  }

  for (size_t offset = sizeof(ACPI_TABLE_MADT); offset < table->Length;) {
    auto subheader = reinterpret_cast<const ACPI_SUBTABLE_HEADER *>(
        reinterpret_cast<const uint8_t *>(table) + offset);
    if (subheader->Length < sizeof(ACPI_SUBTABLE_HEADER)) {
      break;
    }

    if (subheader->Type == ACPI_MADT_TYPE_INTERRUPT_OVERRIDE) {
      auto entry = reinterpret_cast<const ACPI_MADT_INTERRUPT_OVERRIDE *>(subheader);

      // Both fields state the deviation from what the bus normally does, and in both the value
      // meaning "whatever that is" is zero -- so only the explicit setting is acted on.
      Overrides.push_back({.source = entry->SourceIrq,
                           .global = entry->GlobalIrq,
                           .level = (entry->IntiFlags & 0xc) == 0xc,
                           .activeLow = (entry->IntiFlags & 3) == 3});
    }

    offset += subheader->Length;
  }

  AcpiPutTable(table);
}

void readMcfg() {
  Read = true;

  ACPI_TABLE_HEADER *table = nullptr;
  char signature[] = ACPI_SIG_MCFG;
  if (ACPI_FAILURE(AcpiGetTable(signature, 1, &table))) {
    base::logInfo("No MCFG, so AML cannot reach configuration space on this machine.");

    return;
  }

  for (auto offset = sizeof(ACPI_TABLE_MCFG);
       offset + sizeof(ACPI_MCFG_ALLOCATION) <= table->Length;
       offset += sizeof(ACPI_MCFG_ALLOCATION)) {
    auto entry = reinterpret_cast<const ACPI_MCFG_ALLOCATION *>(
        reinterpret_cast<const uint8_t *>(table) + offset);

    Windows.push_back({.address = entry->Address,
                       .segment = entry->PciSegment,
                       .firstBus = entry->StartBusNumber,
                       .lastBus = entry->EndBusNumber});

    base::logInfo("PCI segment %u buses %u to %u are configured at %llx.", entry->PciSegment,
                  entry->StartBusNumber, entry->EndBusNumber,
                  static_cast<unsigned long long>(entry->Address));
  }

  AcpiPutTable(table);
}
} // namespace

void interruptOverride(uint32_t source, uint32_t &number, uint32_t &flags) {
  if (!ReadMadt) {
    readMadt();
  }

  for (const auto &entry : Overrides) {
    if (entry.source != source) {
      continue;
    }

    number = entry.global;
    if (entry.level) {
      flags |= kInterruptLevel;
    }

    if (entry.activeLow) {
      flags |= kInterruptActiveLow;
    }

    return;
  }
}

uint64_t configurationWindow(uint16_t segment, uint8_t bus) {
  if (!Read) {
    readMcfg();
  }

  for (const auto &window : Windows) {
    if ((window.segment == segment) && (bus >= window.firstBus) && (bus <= window.lastBus)) {
      // The window's base addresses bus zero of the range it covers, so a bus partway through it is
      // that many bus-sized steps in. Subtracting the first bus is what a window that does not
      // start at zero needs and what one that does is unaffected by.
      return window.address + (static_cast<uint64_t>(bus - window.firstBus) << 20);
    }
  }

  return 0;
}
} // namespace desktop::acpi

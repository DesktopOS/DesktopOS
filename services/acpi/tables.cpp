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

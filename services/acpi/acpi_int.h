/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   ACPI service (internal)
 *   Desktop ACPI Service
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>

namespace desktop::acpi {

// Where AcpiOsGetRootPointer answers from. The service does not go looking for the root pointer:
// the Device Manager mints a mapping of the page the kernel said it was on and hands it over with
// the device, so the physical address arrives with the binding and is recorded here before ACPICA
// is started. Zero until then, which is a bug rather than a machine without ACPI -- nothing binds
// this service on a machine that publishes no root pointer.
void setRootPointer(uint64_t address);

// Where a PCI function's configuration space is, physically, from the MCFG. The address of the
// function at the start of `bus`, to which its own offset is added. Zero for a segment and bus no
// window covers, which is AML naming configuration space this machine does not map.
//
// Read on the first call, so the tables have to be loaded before it.
uint64_t configurationWindow(uint16_t segment, uint8_t bus);

// Drains whatever AcpiOsExecute was handed. Called where it is known to be safe to run ACPICA
// reentrantly, which is between operations rather than inside one.
void runDeferredWork();
} // namespace desktop::acpi

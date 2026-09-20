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

// Brings ACPICA up to the point where the tables are loaded and readable, and no further: no
// namespace objects have been initialized and no control method has run. Throws on failure.
void loadTables();

// Drains whatever AcpiOsExecute was handed. Called where it is known to be safe to run ACPICA
// reentrantly, which is between operations rather than inside one.
void runDeferredWork();
} // namespace desktop::acpi

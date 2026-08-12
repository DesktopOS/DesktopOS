/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   ACPI support
 *   Desktop Kernel Core Component
 **********************************************************/
#include <kernel/acpi.h>
#include <kernel/debug.h>
#include <kernel/kernel.h>

#define THROW_ON_FAILURE(x)                                                                        \
  if (x != AE_OK) {                                                                                \
    DbgPrintf("Acpi failure: %x", x);                                                              \
    throw InvalidOperationException();                                                             \
  }

namespace desktop::kernel::acpi {

void enable() {
  DbgPrintf("Enabling ACPI subsystem");
  THROW_ON_FAILURE(AcpiEnableSubsystem(ACPI_FULL_INITIALIZATION));

  DbgPrintf("Initializing ACPI objects");
  THROW_ON_FAILURE(AcpiInitializeObjects(ACPI_FULL_INITIALIZATION));

  // Enable APIC mode.
  ACPI_OBJECT obj;
  obj.Type = ACPI_TYPE_INTEGER;
  obj.Integer.Value = 1;

  ACPI_OBJECT_LIST params;
  params.Count = 1;
  params.Pointer = &obj;

  char path[] = "\\_PIC";
  auto status = AcpiEvaluateObject(nullptr, path, &params, nullptr);
  if (status != AE_NOT_FOUND) {
    THROW_ON_FAILURE(status);
  }
}

void initialize() {
  DbgPrintf("Initializing ACPI subsystem");
  THROW_ON_FAILURE(AcpiInitializeSubsystem());

  DbgPrintf("Initializing ACPI tables");
  THROW_ON_FAILURE(AcpiInitializeTables(nullptr, 0, true));

  DbgPrintf("Loading ACPI tables");
  THROW_ON_FAILURE(AcpiLoadTables());
}

void shutdown() {
  DbgPrintf("Shutting down");
  asm volatile("cli");
  AcpiEnterSleepStatePrep(5);
  AcpiEnterSleepState(5);
}
} // namespace desktop::kernel::acpi

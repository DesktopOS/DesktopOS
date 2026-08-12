/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   ACPI support (internal)
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once

// Bring-up is in two phases so that the MADT can be read between them. Both need a thread to run
// on: AcpiOsGetThreadId and AcpiOsExecute have nothing to answer with before the scheduler exists.
namespace desktop::kernel::acpi {
// Starts the interpreter and evaluates \_PIC(1), which tells the firmware that the APIC interrupt
// model is in use. Belongs after the IO APICs the MADT describes have been programmed.
void enable();

// Loads the tables, which is everything AcpiGetTable needs.
void initialize();

// Enters S5. Does not return.
void shutdown();
} // namespace desktop::kernel::acpi

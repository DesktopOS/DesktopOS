/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   ACPI support
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once

// ACPICA's own headers. They are reached from here rather than being included directly so that the
// two suppressions below sit in one place: every source that reads a table needs them.
//
// Angle brackets, not the quotes upstream uses: this file is itself kernel/acpi.h, and a quoted
// include would resolve to it and be swallowed by the pragma once above.
extern "C" {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
// ACPI_MADT_OEM_DATA is an empty struct: trailing OEM bytes with no fixed
// length. Sizing it 0 in C and 1 here is exactly what upstream intends.
#pragma clang diagnostic ignored "-Wextern-c-compat"
#include <acpi.h>
#pragma clang diagnostic pop
}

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

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   ACPICA headers
 *   Desktop ACPI Service
 **********************************************************/
#pragma once

// ACPICA's headers, included through this file so the C linkage and the warning suppressions are in
// one place: every source in this service needs them, and a declaration seen without C linkage
// names a symbol the library does not define.
extern "C" {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
// ACPI_MADT_OEM_DATA is an empty struct: trailing OEM bytes with no fixed length. Sizing it 0 in C
// and 1 here is exactly what upstream intends.
#pragma clang diagnostic ignored "-Wextern-c-compat"
#include <acpi.h>
#pragma clang diagnostic pop
}

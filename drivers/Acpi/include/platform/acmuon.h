#pragma once

#if defined(__x86_64__)
#define ACPI_MACHINE_WIDTH  64
#else
#define ACPI_MACHINE_WIDTH  32
#endif

#define ACPI_USE_SYSTEM_CLIBRARY
#define ACPI_USE_STANDARD_HEADERS


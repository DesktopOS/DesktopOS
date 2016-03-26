#pragma once

#if defined(__x86_64__)
#define ACPI_MACHINE_WIDTH  64
#else
#define ACPI_MACHINE_WIDTH  32
#endif

#define ACPI_USE_SYSTEM_CLIBRARY
#define ACPI_USE_STANDARD_HEADERS
#define ACPI_USE_LOCAL_CACHE
#define ACPI_NO_ERROR_MESSAGES
#undef ACPI_DEBUG_OUTPUT

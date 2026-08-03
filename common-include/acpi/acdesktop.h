/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   ACPICA host configuration
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once

/*
 * The host configuration header ACPICA would carry in source/include/platform
 * for a target it knows about. It is reached from the generated acenv.h, which
 * includes it in the branch upstream leaves as "#error Unknown target
 * environment" -- see tools/patch-acenv.py.
 */

#if defined(__x86_64__)
#define ACPI_MACHINE_WIDTH 64
#else
#define ACPI_MACHINE_WIDTH 32
#endif

#define ACPI_USE_SYSTEM_CLIBRARY
#define ACPI_USE_STANDARD_HEADERS
#define ACPI_USE_LOCAL_CACHE
#define ACPI_NO_ERROR_MESSAGES
#undef ACPI_DEBUG_OUTPUT

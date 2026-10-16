/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   ACPICA host configuration
 *   Desktop Shared Component
 **********************************************************/
#pragma once

/*
 * The host configuration header ACPICA would carry in source/include/platform
 * for a target it knows about. It is reached from the generated acenv.h, which
 * includes it in the branch upstream leaves as "#error Unknown target
 * environment" -- see tools/patch-acenv.py.
 *
 * Two hosts share it. The kernel compiles ACPICA with KERNEL defined, to read
 * the tables needed to start the machine; the Acpi service compiles it without
 * and owns the namespace and interpreter. The differences are below.
 */

#if defined(__x86_64__)
#define ACPI_MACHINE_WIDTH 64
#else
#define ACPI_MACHINE_WIDTH 32
#endif

#define ACPI_USE_SYSTEM_CLIBRARY
#define ACPI_USE_STANDARD_HEADERS
#define ACPI_USE_LOCAL_CACHE
#undef ACPI_DEBUG_OUTPUT

#ifdef KERNEL
/*
 * The kernel does not need the messages: it only reads fixed-format tables, and
 * a message would arrive before there is anywhere to print it.
 */
#define ACPI_NO_ERROR_MESSAGES
#endif

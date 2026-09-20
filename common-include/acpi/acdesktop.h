/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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
 * Two hosts share it. The kernel compiles ACPICA with KERNEL defined and reads
 * the tables the machine cannot start without; the Acpi service compiles it
 * without and owns the namespace, the interpreter and everything built on them.
 * What differs between them is below; everything above is the same host either
 * way.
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
 * The kernel has no use for the strings: what it reads are fixed-format tables
 * with no method to fail in, and a message about one would arrive before there
 * is anywhere to put it.
 */
#define ACPI_NO_ERROR_MESSAGES
#endif

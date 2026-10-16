/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   lwIP architecture
 *   Desktop Network Service
 **********************************************************/
#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Both architectures are little endian; lwIP's default byte order is big.
#define BYTE_ORDER LITTLE_ENDIAN

// Defined in stack.cpp: assertions and diagnostics go to the log, and an assertion stops the
// service, since lwIP's state is not trustworthy after one.
void desktopLwipDiagnostic(const char *format, ...) __attribute__((format(printf, 1, 2)));
void desktopLwipAssert(const char *message, const char *file, int line) __attribute__((noreturn));
uint32_t desktopLwipRandom(void);

#define LWIP_PLATFORM_DIAG(arguments) desktopLwipDiagnostic arguments
#define LWIP_PLATFORM_ASSERT(message) desktopLwipAssert(message, __FILE__, __LINE__)
#define LWIP_RAND() desktopLwipRandom()

#ifdef __cplusplus
}
#endif

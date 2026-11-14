/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Pigweed's log facade, for Sapphire
 *   Desktop Drivers
 **********************************************************/
#pragma once

#include "pw_preprocessor/arguments.h"
#include "pw_preprocessor/compiler.h"
#include "pw_preprocessor/util.h"

PW_EXTERN_C_START

// Writes one of Pigweed's log lines: to the system log in the driver (log.cpp), and to standard
// error on the build machine (log_native.cpp). A fatal one ends the program and does not return,
// which is what pw_assert_log's checks rely on.
void desktop_pigweed_log(int level, const char *module, const char *file, int line,
                         const char *format, ...) PW_PRINTF_FORMAT(5, 6);

PW_EXTERN_C_END

#define PW_HANDLE_LOG(level, module, flags, message, ...)                                          \
  desktop_pigweed_log((level), (module), __FILE__, __LINE__, message PW_COMMA_ARGS(__VA_ARGS__))

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Pigweed's log facade on the build machine
 *   Desktop Drivers
 **********************************************************/
#include "pw_log/levels.h"
#include "pw_log_backend/log_backend.h"

#include <cstdarg>
#include <cstdio>
#include <cstdlib>

// Standard error, for the tests run on the build machine; overrides/pw_log_backend/log_backend.h
// declares it.
extern "C" void desktop_pigweed_log(int level, const char *module, const char *file, int line,
                                    const char *format, ...) {
  std::fprintf(stderr, "%s %s:%d %s: ", module, file, line,
               level >= PW_LOG_LEVEL_ERROR ? "error" : "log");
  va_list arguments;
  va_start(arguments, format);
  std::vfprintf(stderr, format, arguments);
  va_end(arguments);
  std::fputc('\n', stderr);
  if (level >= PW_LOG_LEVEL_FATAL) {
    std::abort();
  }
}

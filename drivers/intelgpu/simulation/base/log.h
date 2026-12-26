/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Logging for host tests
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <cstdarg>
#include <cstdio>

// Stands in for the base library's log on the build machine: a test counts what went wrong, and
// prints everything with INTELGPU_TEST_LOG set in its environment.
namespace desktop::base {

struct TestLog {
  static inline unsigned errors = 0;
  static inline bool shown = false;

  static void write(const char *level, const char *format, va_list arguments) {
    if (shown) {
      printf("  %s ", level);
      vprintf(format, arguments);
      printf("\n");
    }
  }
};

#define DESKTOP_TEST_LOG(name, level, count)                                                       \
  __attribute__((format(printf, 1, 2))) inline void name(const char *format, ...) {                \
    va_list arguments;                                                                             \
    va_start(arguments, format);                                                                   \
    TestLog::write(level, format, arguments);                                                      \
    va_end(arguments);                                                                             \
    TestLog::errors += count;                                                                      \
  }
DESKTOP_TEST_LOG(logDebug, "DEBUG", 0)
DESKTOP_TEST_LOG(logInfo, "INFO", 0)
DESKTOP_TEST_LOG(logWarning, "WARN", 0)
DESKTOP_TEST_LOG(logError, "ERR", 1)
#undef DESKTOP_TEST_LOG
} // namespace desktop::base

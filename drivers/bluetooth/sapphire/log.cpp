/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Pigweed's log facade in the Bluetooth driver
 *   Desktop Drivers
 **********************************************************/
#include "pw_log/levels.h"
#include "pw_log_backend/log_backend.h"

#include <base/log.h>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>

// The system log, under the driver's name, with Pigweed's module (Sapphire's layer, such as
// "gap-le") in front; overrides/pw_log_backend/log_backend.h declares it.
extern "C" void desktop_pigweed_log(int level, const char *module, const char *file, int line,
                                    const char *format, ...) {
  using desktop::base::LogLevel;
  auto mapped = (level >= PW_LOG_LEVEL_FATAL)   ? LogLevel::kFatal
                : (level >= PW_LOG_LEVEL_ERROR) ? LogLevel::kError
                : (level >= PW_LOG_LEVEL_WARN)  ? LogLevel::kWarning
                : (level >= PW_LOG_LEVEL_INFO)  ? LogLevel::kInfo
                                                : LogLevel::kDebug;
  char message[512];
  va_list arguments;
  va_start(arguments, format);
  std::vsnprintf(message, sizeof(message), format, arguments);
  va_end(arguments);

  if (mapped >= LogLevel::kError) {
    desktop::base::log(mapped, "%s: %s (%s:%d)", module, message, file, line);
  } else {
    desktop::base::log(mapped, "%s: %s", module, message);
  }
  if (mapped == LogLevel::kFatal) {
    std::abort();
  }
}

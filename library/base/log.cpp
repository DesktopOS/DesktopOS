/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Logging
 *   Desktop Base Library
 **********************************************************/
#include <base/log.h>
#include <base/system/debug.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The bottom layer of logging: formatting, and the fallback destination when nothing better is
// installed. Anything needing a channel is in library/base-cpp, above the RPC stack.
namespace desktop::base {
namespace {

// Set once by whatever library provides logging, read by every call below. Neither atomic nor
// locked: written by a static constructor before the program's code runs, only read afterwards (as
// in files.cpp).
const LogOperations *Installed = nullptr;

// This program's log tag. A pointer rather than a copy, since it is a literal or the process name,
// both of which outlive logging.
const char *Tag = nullptr;

// The fallback threshold, matching the Logger's default so lines are kept on the same terms either
// way: info in test builds and warning in production, matching the installed system.log.level.
#ifdef DBG
LogLevel Threshold = LogLevel::kInfo;
#else
LogLevel Threshold = LogLevel::kWarning;
#endif

// Whether DESKTOP_LOG has been read. Read on demand rather than when the tag is set because on the
// dynamic path the tag is known before the environment (the constructor filling environ has not run
// yet). trace.cpp does the same for DESKTOP_TRACE.
bool ThresholdSettled = false;

// Four-character level labels, so lines at different levels align. These are for display;
// logLevelName gives the names people type.
const char *nameOf(LogLevel level) {
  switch (level) {
  case LogLevel::kTrace:
    return "TRCE";
  case LogLevel::kDebug:
    return "DBUG";
  case LogLevel::kInfo:
    return "INFO";
  case LogLevel::kWarning:
    return "WARN";
  case LogLevel::kError:
    return "ERR ";
  case LogLevel::kFatal:
    return "FATL";
  }

  return "????";
}

} // namespace

// Writes straight to the kernel's debug port. Used when there is no Logger (programs without a log
// library, anything before the Logger starts, and the Loader that starts it), and as the Logger's
// own output.
//
// The level and tag are formatted in here, since the port only carries bytes; formatting in one
// place makes fallback lines look the same as Logger lines.
void logToPort(LogLevel level, const char *tag, const char *message, size_t length) {
  char line[kMaxLogLength + 64];

  auto used = snprintf(line, sizeof(line), "%s %s: ", nameOf(level), tag ? tag : "?");
  if (used < 0) {
    return;
  }

  auto at = static_cast<size_t>(used);
  if (at >= sizeof(line) - 1) {
    at = sizeof(line) - 2;
  }

  auto room = sizeof(line) - at - 2;
  auto moved = (length < room) ? length : room;
  memcpy(line + at, message, moved);
  at += moved;
  line[at++] = '\n';

  size_t written = 0;
  debugWrite(line, at, &written);
}

void setLogOperations(const LogOperations *operations) { Installed = operations; }

void logToDebugPort() { Installed = nullptr; }

const LogOperations *logOperations() { return Installed; }

void logSync() {
  const auto *operations = Installed;
  if (operations && operations->sync) {
    operations->sync();
  }
}

void setLogTag(const char *tag) { Tag = tag; }

const char *logTag() { return Tag; }

void setLogThreshold(LogLevel level) {
  // Setting the threshold explicitly overrides the environment, so DESKTOP_LOG must not be read
  // over it later.
  ThresholdSettled = true;
  Threshold = level;
}

void setLogThreshold(const char *specification) {
  ThresholdSettled = true;

  // Only two kinds of item matter here: the default, and an override for this program; the last one
  // wins.
  //
  // Invalid items are not reported: with no Logger underneath, the only place to report is the
  // port, and every program would print the same complaint about one typo.
  logWalkSpecification(
      specification,
      [](const char *tag, size_t length, LogLevel level) {
        if (!tag) {
          Threshold = level;
        } else if (Tag && (strlen(Tag) == length) && !strncmp(Tag, tag, length)) {
          Threshold = level;
        }
      },
      [](const char *, size_t) {});
}

LogLevel logThreshold() {
  if (!ThresholdSettled) {
    // Before parsing, so anything reached from here cannot recurse and read the environment again.
    ThresholdSettled = true;
    setLogThreshold(getenv("DESKTOP_LOG"));
  }

  return Threshold;
}

bool logEnabled(LogLevel level) {
  const auto *operations = Installed;

  // With nothing installed, lines go to the port and this program's threshold applies, since the
  // Logger's filter never sees them.
  return operations ? operations->enabled(level, Tag) : (level >= logThreshold());
}

void logTaggedv(LogLevel level, const char *tag, const char *format, va_list arguments) {
  const auto *operations = Installed;

  // Check the level before formatting, so discarded lines cost no vsnprintf.
  if (operations ? !operations->enabled(level, tag) : (level < logThreshold())) {
    return;
  }

  // A fixed stack buffer so this works anywhere, including out-of-memory handlers.
  char message[kMaxLogLength];
  auto used = vsnprintf(message, sizeof(message), format, arguments);

  if (used < 0) {
    return;
  }

  auto length = static_cast<size_t>(used);

  // vsnprintf reports the full length. Longer lines are truncated and marked so readers know text
  // is missing.
  if (length >= sizeof(message)) {
    length = sizeof(message) - 1;
    static constexpr char kElision[] = "...";
    memcpy(message + length - (sizeof(kElision) - 1), kElision, sizeof(kElision) - 1);
  }

  if (operations) {
    operations->write(level, tag, message, length);
    return;
  }

  logToPort(level, tag, message, length);
}

void logTagged(LogLevel level, const char *tag, const char *format, ...) {
  va_list arguments;
  va_start(arguments, format);
  logTaggedv(level, tag, format, arguments);
  va_end(arguments);
}

void logv(LogLevel level, const char *format, va_list arguments) {
  logTaggedv(level, Tag, format, arguments);
}

void log(LogLevel level, const char *format, ...) {
  va_list arguments;
  va_start(arguments, format);
  logTaggedv(level, Tag, format, arguments);
  va_end(arguments);
}

// One function per level. A macro because they differ only in two tokens and varargs cannot be
// forwarded otherwise; each passes a va_list to logTaggedv.
#define DesktopDefineLogLevel(function, level)                                                     \
  void function(const char *format, ...) {                                                         \
    va_list arguments;                                                                             \
    va_start(arguments, format);                                                                   \
    logTaggedv(level, Tag, format, arguments);                                                     \
    va_end(arguments);                                                                             \
  }

DesktopDefineLogLevel(logTrace, LogLevel::kTrace) DesktopDefineLogLevel(logDebug, LogLevel::kDebug)
    DesktopDefineLogLevel(logInfo, LogLevel::kInfo)
        DesktopDefineLogLevel(logWarning, LogLevel::kWarning)
            DesktopDefineLogLevel(logError, LogLevel::kError)
                DesktopDefineLogLevel(logFatal, LogLevel::kFatal)

#undef DesktopDefineLogLevel
} // namespace desktop::base

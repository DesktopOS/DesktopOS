/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Logging
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <desktop/export.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

namespace desktop::base {

// Log severity, in increasing order. A filter keeps everything at or above its level.
//
// The conventional names, so someone other than the author can choose later, without rebuilding,
// how much of a program's output to see.
enum class LogLevel : uint32_t {
  // Every step, for bringing up something that does not work yet.
  kTrace,

  // What a program did, one line per operation.
  kDebug,

  // Notable events: a service started, a volume mounted, a driver claimed a device. The default
  // level, and what a quiet, working boot consists of.
  kInfo,

  // Something is wrong, but the program continued.
  kWarning,

  // Something is wrong, and the program did not do what was asked.
  kError,

  // The program is about to stop.
  kFatal
};

// Level names in enumeration order, so one table serves for indexing by level and searching by
// name.
inline constexpr const char *kLogLevelNames[] = {"trace",   "debug", "info",
                                                 "warning", "error", "fatal"};

// The name of a level, as logParseLevel accepts it.
inline const char *logLevelName(LogLevel level) {
  auto index = static_cast<size_t>(level);
  return (index < (sizeof(kLogLevelNames) / sizeof(*kLogLevelNames))) ? kLogLevelNames[index] : "?";
}

// Parses a level name, case-insensitively: "info", "WARN", "warning". False for an unknown name,
// which the caller reports rather than guessing.
//
// Inline here rather than in one of its readers: system.log.level and the base library's
// DESKTOP_LOG must accept the same spellings, and one reader is a native test linking no library.
inline bool logParseLevel(const char *name, size_t length, LogLevel &level) {
  auto matches = [&](const char *candidate) {
    size_t at = 0;
    for (; (at < length) && candidate[at]; ++at) {
      auto letter = name[at];
      if (((letter >= 'A') && (letter <= 'Z') ? (letter - 'A' + 'a') : letter) != candidate[at]) {
        return false;
      }
    }

    return (at == length) && !candidate[at];
  };

  for (size_t i = 0; i < (sizeof(kLogLevelNames) / sizeof(*kLogLevelNames)); ++i) {
    if (matches(kLogLevelNames[i])) {
      level = static_cast<LogLevel>(i);
      return true;
    }
  }

  // Two spellings for one level each: "warn" is what people write and "warning" is the enumerator's
  // name.
  if (matches("warn")) {
    level = LogLevel::kWarning;
    return true;
  }

  if (matches("err")) {
    level = LogLevel::kError;
    return true;
  }

  return false;
}

// Parses the syntax used by DESKTOP_LOG and the command line's `log=`: comma-separated items, each
// a default level alone or `tag=level`.
//
// Calls `visit(tag, tagLength, level)` for each valid item, with a null tag for the default. Items
// with no valid level go to `reject(text, textLength)` and parsing continues: this is used while
// debugging, and rejecting the whole specification over one typo would be unhelpful. Empty items
// are skipped.
//
// Defined here, like logParseLevel, so the base library's fallback threshold and the Logger's
// filter share one parser.
template <class Visit, class Reject>
void logWalkSpecification(const char *specification, Visit visit, Reject reject) {
  for (const char *at = specification ? specification : ""; *at;) {
    const char *end = at;
    while (*end && (*end != ',')) {
      ++end;
    }

    const char *separator = at;
    while ((separator < end) && (*separator != '=')) {
      ++separator;
    }

    const bool tagged = separator != end;
    const char *name = tagged ? (separator + 1) : at;

    LogLevel level = LogLevel::kInfo;
    if (end == at) {
      // An empty item, as a trailing comma leaves.
    } else if (logParseLevel(name, static_cast<size_t>(end - name), level)) {
      visit(tagged ? at : nullptr, tagged ? static_cast<size_t>(separator - at) : 0, level);
    } else {
      reject(at, static_cast<size_t>(end - at));
    }

    at = *end ? (end + 1) : end;
  }
}

// Logs a message at a level under this program's tag.
//
// Log lines are separate from printf output: what a service reports about itself is logging, and
// what a program produces is output (see services/output.md). Services and drivers should use this,
// not printf.
//
// The format string is printf's. Formatting happens here, since only this program knows how long
// its arguments live.
Export void log(LogLevel level, const char *format, ...) __attribute__((format(printf, 2, 3)));
Export void logv(LogLevel level, const char *format, va_list arguments);

// One function per level, for call sites that know their level; `log` is for choosing it at run
// time.
Export void logTrace(const char *format, ...) __attribute__((format(printf, 1, 2)));
Export void logDebug(const char *format, ...) __attribute__((format(printf, 1, 2)));
Export void logInfo(const char *format, ...) __attribute__((format(printf, 1, 2)));
Export void logWarning(const char *format, ...) __attribute__((format(printf, 1, 2)));
Export void logError(const char *format, ...) __attribute__((format(printf, 1, 2)));
Export void logFatal(const char *format, ...) __attribute__((format(printf, 1, 2)));

// Logs under another tag, for a program speaking for something else, such as a driver naming its
// device.
Export void logTagged(LogLevel level, const char *tag, const char *format, ...)
    __attribute__((format(printf, 3, 4)));
Export void logTaggedv(LogLevel level, const char *tag, const char *format, va_list arguments);

// Sets this program's log tag. Defaults to the name the process was created with.
Export void setLogTag(const char *tag);
Export const char *logTag();

// The longest line sent whole. Longer lines are truncated and marked, so a reader knows text is
// missing.
//
// A fixed buffer so logging works anywhere, including out of memory.
inline constexpr size_t kMaxLogLength = 1024;

// Writes one formatted line to the kernel's debug port with its level and tag, without filtering.
//
// For log targets, not callers: a line reaching a target has already passed a filter, and filtering
// it again (through the fallback's threshold) would drop lines the Logger's filter kept.
Export void logToPort(LogLevel level, const char *tag, const char *message, size_t length);

// A table of log output functions.
//
// A table rather than direct calls because reaching the Logger needs a Cap'n Proto client and an
// executor, both linked above this library; <base/files.h> uses the same arrangement.
//
// Unlike an empty file table (where file calls return ENOSYS), an empty log table still logs: lines
// go to the kernel's debug port, one system call away. The Loader, which has no Logger to use, logs
// this way.
struct LogOperations {
  // Writes a formatted line that already passed the level filter. `length` excludes the terminator.
  void (*write)(LogLevel level, const char *tag, const char *message, size_t length);

  // Whether a line at this level would be kept, so callers can skip formatting discarded lines.
  // Tables that do not filter return true.
  bool (*enabled)(LogLevel level, const char *tag);

  // Returns once every line this program wrote before the call is stored; see logSync. Null in a
  // table with nowhere to store them.
  void (*sync)();
};

// Installs the table; whatever provides logging does this once before use. Null uninstalls, which
// only logToDebugPort does.
Export void setLogOperations(const LogOperations *operations);

// Sends this program's lines straight to the kernel's debug port, whatever was installed.
//
// Bypasses the Logger client and its queue. Used by the Logger, bootstrap code and services
// requiring synchronous diagnostics. Filtering uses logThreshold(), including DESKTOP_LOG.
Export void logToDebugPort();

// What is installed, or null in a program that has said it wants the port.
Export const LogOperations *logOperations();

// The fallback's threshold, for programs without a log library or whose Logger is unreachable.
//
// The Logger's filter never sees these lines, so there is a separate threshold here, defaulting to
// info like the Logger's. Ignored once a table is installed, since the Logger then decides.
Export void setLogThreshold(LogLevel level);
Export LogLevel logThreshold();

// Sets the fallback threshold from the DESKTOP_LOG / `log=` syntax: a default level followed by any
// number of comma-separated `tag=level` overrides. The level applying to this program's tag is
// used.
//
// Unknown level names and overrides for other programs are ignored, so a typo does not reject the
// whole specification.
Export void setLogThreshold(const char *specification);

// Whether a line at this level would be kept. Worth checking before building an expensive message.
Export bool logEnabled(LogLevel level);

// Returns after the Logger attempts to store earlier accepted lines from this program, or at once
// on a boot that keeps none (without keeplog=<path>). For a program about to do something that may
// stop the machine, such as a driver's first command to a device, so its lines explaining what it
// was about to do can survive. Costs a round trip to the Logger, and a flush of the log file when
// it is kept. Waits for the disk the log is kept on, so it must not be called while that disk is
// suspended for a suspend to RAM, which would hold it until waking. See services/output.md.
Export void logSync();
} // namespace desktop::base

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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

// How much a line matters. The order is the order, and a filter keeps everything at or above the
// level it was set to.
//
// The names are the ones every logging system has, and they are worth having for the same reason:
// what a level does is let somebody who is not the author decide, later and without rebuilding,
// how much of what a program has to say they want to hear.
enum class LogLevel : uint32_t {
  // Every step of something, for when a thing is being brought up and nothing works yet.
  kTrace,

  // What a program did, at the granularity of one operation.
  kDebug,

  // Something worth knowing happened: a service started, a volume mounted, a driver claimed a
  // device. This is the default and it is what a quiet, working boot consists of.
  kInfo,

  // Something is wrong and the program carried on.
  kWarning,

  // Something is wrong and the program did not do what was asked.
  kError,

  // The program is about to stop.
  kFatal
};

// The names a level is written as, in the enumeration's order, so that indexing by level and
// searching by name are the same table.
inline constexpr const char *kLogLevelNames[] = {"trace",   "debug", "info",
                                                 "warning", "error", "fatal"};

// The name a level is written as, which is what logParseLevel accepts.
inline const char *logLevelName(LogLevel level) {
  auto index = static_cast<size_t>(level);
  return (index < (sizeof(kLogLevelNames) / sizeof(*kLogLevelNames))) ? kLogLevelNames[index] : "?";
}

// Reads a level the way a configuration file or a command line writes one, in any case: "info",
// "WARN", "warning". False for a name that is not one, which a caller reports rather than guessing
// at.
//
// Here, inline, rather than in either of the programs that read a level. The Logger's Log.json and
// the DESKTOP_LOG the base library reads have to accept the same spellings or a person writing one
// of them is wrong about the other; and one of the readers is a native test that links no library
// at all, so a definition would have to be a third copy.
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

  // The two spellings that are one level. "warn" is what people write and "warning" is what the
  // enumeration is called, and refusing either would be refusing a file somebody sensibly wrote.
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

// Walks the syntax DESKTOP_LOG and the command line's `log=` are written in: items separated by
// commas, each of them either a level on its own -- which is the default -- or `tag=level`.
//
// `visit(tag, tagLength, level)` is called for each item that reads as one, the default arriving
// with a null tag. An item that names no level goes to `reject(text, textLength)` and the walk
// carries on: this is what a person reaches for while something is going wrong, and refusing the
// whole request over one misspelling would be the worst moment to be strict. An empty item is
// neither, and is passed over.
//
// Here rather than in either reader, for the reason logParseLevel is: the base library's fallback
// threshold and the Logger's filter are two answers to one syntax, and a syntax with two parsers is
// a syntax with two dialects.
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
      // Nothing between two commas, which is what a trailing one leaves.
    } else if (logParseLevel(name, static_cast<size_t>(end - name), level)) {
      visit(tagged ? at : nullptr, tagged ? static_cast<size_t>(separator - at) : 0, level);
    } else {
      reject(at, static_cast<size_t>(end - at));
    }

    at = *end ? (end + 1) : end;
  }
}

// Says something, at a level, under this program's tag.
//
// A log line is the system talking about itself, and it does not go where printf goes. This is the
// whole of the distinction services/output.md is about: what a service says about what it is doing
// is a log line, and what a program answers with is its output. **A service or a driver should
// reach for this and not for printf.**
//
// The format string is the C library's. The line is formatted here rather than at the far end,
// because the arguments are this program's and only this program knows how long they live.
Export void log(LogLevel level, const char *format, ...) __attribute__((format(printf, 2, 3)));
Export void logv(LogLevel level, const char *format, va_list arguments);

// One per level, which is what a call site actually wants to write. `log` taking a level is for the
// handful of places that choose one at run time; everywhere else knows which it means, and saying
// so in the name is shorter than saying it in an argument.
Export void logTrace(const char *format, ...) __attribute__((format(printf, 1, 2)));
Export void logDebug(const char *format, ...) __attribute__((format(printf, 1, 2)));
Export void logInfo(const char *format, ...) __attribute__((format(printf, 1, 2)));
Export void logWarning(const char *format, ...) __attribute__((format(printf, 1, 2)));
Export void logError(const char *format, ...) __attribute__((format(printf, 1, 2)));
Export void logFatal(const char *format, ...) __attribute__((format(printf, 1, 2)));

// The same, under a tag that is not this program's. For a program speaking on behalf of something
// else -- a driver naming the device rather than itself.
Export void logTagged(LogLevel level, const char *tag, const char *format, ...)
    __attribute__((format(printf, 3, 4)));
Export void logTaggedv(LogLevel level, const char *tag, const char *format, va_list arguments);

// What this program's lines are tagged with. Defaults to the name the process was created with,
// which is what almost every existing call site spells out by hand in its format string.
Export void setLogTag(const char *tag);
Export const char *logTag();

// The longest line that will be sent whole. The rest is dropped, with the line marked so that a
// reader knows something is missing rather than seeing a sentence that stops.
//
// A fixed buffer because this must work from anywhere, including out of memory: a logger that
// allocates is one that cannot report the failure to allocate.
inline constexpr size_t kMaxLogLength = 1024;

// Writes one already-formatted line to the kernel's debug port, with its level and tag in front of
// it, and consults no filter at all.
//
// This is what a *target* does, as distinct from what a caller does. Everything above has a filter
// to get past first; by the time a line reaches here somebody has already decided to keep it, and
// asking a second time is how the Logger came to drop the lines its own filter had kept -- its
// target went back through the fallback, which filtered them again on terms that were not the
// Logger's.
Export void logToPort(LogLevel level, const char *tag, const char *message, size_t length);

// What a log line can be sent through, as a table of function pointers rather than as a call.
//
// Because of where the two halves live, which is the arrangement <base/files.h> already uses for
// the same reason: reaching the Logger means a Cap'n Proto client on an executor, and both are
// linked above this library rather than in it.
//
// What is different is what an empty table means. An empty file table means a program genuinely
// cannot open a file, so those calls answer ENOSYS. But a program with no table here can still log:
// the kernel's port is one system call away, and that is where the line goes. So the fallback is
// not an error path, it is the other target -- and it is the one the Loader uses for everything it
// says, having no Logger to send to.
struct LogOperations {
  // Already formatted and already filtered by level. `length` excludes the terminator.
  void (*write)(LogLevel level, const char *tag, const char *message, size_t length);

  // Whether a line at this level would be kept, so that a caller can skip formatting one that
  // would be thrown away. A table that does not filter answers true.
  bool (*enabled)(LogLevel level, const char *tag);
};

// Installs them, which whatever provides logging does once before anything can ask. Null
// uninstalls; logToDebugPort below is the one caller that means it.
Export void setLogOperations(const LogOperations *operations);

// Sends this program's lines straight to the kernel's debug port, whatever was installed.
//
// libbase-cpp carries the Logger client and installs it in every program that loads it, which is
// the right answer for all but two: the Logger itself, which would be sending its lines to itself,
// and anything running before there is a Logger to send to. Those say so here. It used to be said
// by leaving a source file out of the link, which made the target a property of the build rather
// than a decision the program had made.
Export void logToDebugPort();

// What is installed, or null in a program that has said it wants the port.
Export const LogOperations *logOperations();

// What the fallback keeps, for a program with no log library or one whose Logger is not reachable.
//
// The Logger's own filter cannot answer for these lines: they are the ones that never reach it. So
// there is a second threshold here, it defaults to info the way the Logger's default does, and a
// program that wants more of its own early output says so. Ignored once a table is installed --
// what is kept is then the Logger's business, which is the point of having one.
Export void setLogThreshold(LogLevel level);
Export LogLevel logThreshold();

// The same, out of the syntax DESKTOP_LOG and the command line's `log=` are written in: a default
// level, then any number of `tag=level` overrides, separated by commas. What is applied is
// whichever of the two is in force for this program's tag, because the fallback has one program's
// lines in it and no use for anybody else's.
//
// A name that is not a level is ignored, and so is an override for another program. This is the
// mechanism a person reaches for while something is going wrong, and refusing the whole request
// over one misspelling would be the worst moment to be strict.
Export void setLogThreshold(const char *specification);

// Whether a line at this level would be kept. Worth asking before building an expensive message and
// not worth asking before an ordinary one.
Export bool logEnabled(LogLevel level);
} // namespace desktop::base

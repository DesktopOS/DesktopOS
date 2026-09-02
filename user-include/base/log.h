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

// Whether a line at this level would be kept. Worth asking before building an expensive message and
// not worth asking before an ordinary one.
Export bool logEnabled(LogLevel level);
} // namespace desktop::base

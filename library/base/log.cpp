/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Logging
 *   Desktop Base Library
 **********************************************************/
#include <base/log.h>
#include <base/system/debug.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The bottom of logging: where a line is formatted, and where it goes when nothing better has been
// installed. Everything that needs a channel is in library/base-cpp, above the RPC stack.
namespace desktop::base {
namespace {

// One pointer, set once by whatever library provides logging and read by every call below. Not
// atomic and not locked: it is written before the program's own code runs, from a static
// constructor, and only ever read afterwards. The same arrangement as files.cpp beside it.
const LogOperations *Installed = nullptr;

// What this program's lines are tagged with. A pointer rather than a copy, because what is set here
// is either a literal or the process name, and both outlive the program's logging.
const char *Tag = nullptr;

// What the fallback keeps, which is the Logger's default too: a line that cannot reach the Logger
// should be kept on the same terms as one that can, so far as anything here can arrange it. Info in
// a test build and warning in the product, matching the system.log.level the build installs.
#ifdef DBG
LogLevel Threshold = LogLevel::kInfo;
#else
LogLevel Threshold = LogLevel::kWarning;
#endif

// Whether DESKTOP_LOG has been looked at. Read on demand rather than where the tag is set, because
// on the dynamic path the tag is known before the environment is: the constructor that fills
// environ has not run at that point. The same arrangement trace.cpp makes for DESKTOP_TRACE, and
// for the same reason.
bool ThresholdSettled = false;

// Four characters each, so that lines at different levels start in the same column and a reader
// scanning for the ones that matter is scanning one place. Not the names a level is *written* as --
// those are logLevelName, and they are what a person types rather than what a console shows.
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

// Straight to the kernel's debug port. This is where a line goes when there is no Logger to send it
// to -- a program linking no log library, anything running before the Logger has been started, the
// Loader that starts it -- and it is also what the Logger's own target is.
//
// It formats the level and the tag itself rather than sending them separately, because the port
// takes bytes and nothing on the other end of it knows what a field is. Formatting it in one place
// is what makes a line that took the fallback read the same as one that went through the Logger.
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

void setLogTag(const char *tag) { Tag = tag; }

const char *logTag() { return Tag; }

void setLogThreshold(LogLevel level) {
  // Settled by the fact of having been asked. A program that says what it keeps has overridden the
  // environment, and a later first line must not read DESKTOP_LOG back over the top of it.
  ThresholdSettled = true;
  Threshold = level;
}

void setLogThreshold(const char *specification) {
  ThresholdSettled = true;

  // Two of the items mean something here and the rest are other programs' business: the default,
  // and an override naming this one. Whichever comes last of those wins, so a specification that
  // says the same thing twice is not something to complain about.
  //
  // Nothing is said about an item that is not a level. There is no Logger under this code and the
  // one place a complaint could go is the port, which would mean every program in the system
  // printing the same line about one misspelling.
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
    // Before parsing, so that anything reached from here cannot recurse into this and read the
    // environment a second time.
    ThresholdSettled = true;
    setLogThreshold(getenv("DESKTOP_LOG"));
  }

  return Threshold;
}

bool logEnabled(LogLevel level) {
  const auto *operations = Installed;

  // With nothing installed the line is going to the port, and what is kept is this program's own
  // threshold: the Logger's filter cannot answer for lines that never reach it.
  return operations ? operations->enabled(level, Tag) : (level >= logThreshold());
}

void logTaggedv(LogLevel level, const char *tag, const char *format, va_list arguments) {
  const auto *operations = Installed;

  // Before formatting, which is the whole reason a level is worth asking about: a line nobody keeps
  // should not cost the vsnprintf that would have built it.
  if (operations ? !operations->enabled(level, tag) : (level < logThreshold())) {
    return;
  }

  // On the stack and of a fixed size, because this has to work from anywhere -- including from the
  // handler for having run out of memory, where allocating a line would be the second failure.
  char message[kMaxLogLength];
  auto used = vsnprintf(message, sizeof(message), format, arguments);

  if (used < 0) {
    return;
  }

  auto length = static_cast<size_t>(used);

  // vsnprintf reports what it would have written. A line longer than the buffer is sent truncated
  // and marked, so that a reader sees that something is missing rather than a sentence that stops.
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

// One per level. A macro because the six differ in exactly two tokens and varargs cannot be
// forwarded any other way -- a function taking ... can only pass it on as a va_list, which is what
// logTaggedv below is for and what each of these does.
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

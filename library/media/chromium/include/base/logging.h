// Chromium's logging and checks for the code taken from it (external/chromium): LOG(WARNING) and
// above go to standard error, LOG(FATAL) ends the program, the verbose and debug logs compile to
// nothing, CHECK and NOTREACHED() end the program when they fail, and DCHECK is never evaluated, as
// in an official Chromium build.
#pragma once
#include <base/compiler_specific.h>
#include <ostream>
#include <sstream>
#include <string>

namespace logging {
using LogSeverity = int;
inline constexpr LogSeverity LOGGING_VERBOSE = -1;
inline constexpr LogSeverity LOGGING_INFO = 0;
inline constexpr LogSeverity LOGGING_WARNING = 1;
inline constexpr LogSeverity LOGGING_ERROR = 2;
inline constexpr LogSeverity LOGGING_FATAL = 3;
inline constexpr LogSeverity LOGGING_DFATAL = LOGGING_FATAL;

// The least severe message written, which is a warning until Chromium's tests raise it.
LogSeverity GetMinLogLevel();
void SetMinLogLevel(LogSeverity severity);

// A message, written as it is destroyed; a fatal one ends the program.
class LogMessage {
public:
  LogMessage(const char *file, int line, LogSeverity severity);
  [[clang::noinline]] ~LogMessage();
  LogMessage(const LogMessage &) = delete;
  LogMessage &operator=(const LogMessage &) = delete;
  std::ostream &stream() { return stream_; }

private:
  LogSeverity severity_;
  std::ostringstream stream_;
};

// A check that failed, written as it is destroyed, which ends the program.
class FatalMessage {
public:
  FatalMessage(const char *file, int line, const char *failed);
  [[noreturn, clang::noinline]] ~FatalMessage();
  FatalMessage(const FatalMessage &) = delete;
  FatalMessage &operator=(const FatalMessage &) = delete;
  std::ostream &stream() { return stream_; }

private:
  std::ostringstream stream_;
};

// Takes anything a disabled log streams, so it need not be printable.
struct Discard {
  template <typename T> constexpr const Discard &operator<<(const T &) const { return *this; }
  constexpr const Discard &operator<<(std::ostream &(*)(std::ostream &)) const { return *this; }
};

// Gives the streaming expressions in a conditional the type void.
struct Voidify {
  void operator&(std::ostream &) const {}
  constexpr void operator&(const Discard &) const {}
};
} // namespace logging

#define LOG_IS_ON(severity) true
#define LOG(severity)                                                                              \
  ::logging::LogMessage(__FILE__, __LINE__, ::logging::LOGGING_##severity).stream()
#define LOG_IF(severity, condition) !(condition) ? (void)0 : ::logging::Voidify() & LOG(severity)
#define PLOG(severity) LOG(severity)
#define LOG_ASSERT(condition) CHECK(condition)

// Compiled, so that what they stream is checked, and never run.
#define DISCARDED_LOG true ? (void)0 : ::logging::Voidify() & ::logging::Discard()
#define VLOG(level) DISCARDED_LOG
#define VLOG_IF(level, condition) DISCARDED_LOG
#define VPLOG(level) DISCARDED_LOG
#define DLOG(severity) DISCARDED_LOG
#define DLOG_IF(severity, condition) DISCARDED_LOG
#define DPLOG(severity) DISCARDED_LOG
#define DVLOG(level) DISCARDED_LOG
#define DVLOG_IF(level, condition) DISCARDED_LOG
#define DVPLOG(level) DISCARDED_LOG
#define VLOG_IS_ON(level) false
#define DVLOG_IS_ON(level) false

#define CHECK(condition)                                                                           \
  (condition)                                                                                      \
      ? (void)0                                                                                    \
      : ::logging::Voidify() & ::logging::FatalMessage(__FILE__, __LINE__, #condition).stream()
#define PCHECK(condition) CHECK(condition)
#define CHECK_OP(name, op, a, b) CHECK((a)op(b))
#define CHECK_EQ(a, b) CHECK_OP(EQ, ==, a, b)
#define CHECK_NE(a, b) CHECK_OP(NE, !=, a, b)
#define CHECK_LE(a, b) CHECK_OP(LE, <=, a, b)
#define CHECK_LT(a, b) CHECK_OP(LT, <, a, b)
#define CHECK_GE(a, b) CHECK_OP(GE, >=, a, b)
#define CHECK_GT(a, b) CHECK_OP(GT, >, a, b)

// Off, as in an official Chromium build: the condition and what is streamed compile, so they are
// still checked, and are never evaluated.
#define DCHECK_IS_ON() 0
#define DCHECK(condition)                                                                          \
  (true || (condition)) ? (void)0 : ::logging::Voidify() & ::logging::Discard()
#define DPCHECK(condition) DCHECK(condition)
#define DCHECK_EQ(a, b) DCHECK((a) == (b))
#define DCHECK_NE(a, b) DCHECK((a) != (b))
#define DCHECK_LE(a, b) DCHECK((a) <= (b))
#define DCHECK_LT(a, b) DCHECK((a) < (b))
#define DCHECK_GE(a, b) DCHECK((a) >= (b))
#define DCHECK_GT(a, b) DCHECK((a) > (b))

#define NOTREACHED() ::logging::FatalMessage(__FILE__, __LINE__, "NOTREACHED()").stream()
#define NOTIMPLEMENTED() DISCARDED_LOG
// Chromium reports these without ending the program; here nothing is reported.
#define DUMP_WILL_BE_CHECK(condition) DCHECK(condition)
#define DUMP_WILL_BE_NOTREACHED() DISCARDED_LOG

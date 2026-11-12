/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   syslog() over the Logger
 *   Desktop Base Library
 **********************************************************/
#include <base/log.h>
#include <errno.h>
#include <frg/mutex.hpp>
#include <mlibc/lock.hpp>
#include <stdio.h>
#include <string.h>
#include <syslog.h>
#include <unistd.h>

// In place of mlibc's options/posix/generic/syslog.cpp, which sends each message to a syslog
// daemon on /dev/log. There is none: a program's log lines go to the Logger
// (services/output.md), and syslog() is one more way of writing them. A message is written at the
// level its priority maps to below, under the identity openlog() names, as a line logged with
// desktop::base::logTagged is; the Logger records which program wrote it whatever the identity
// says. With no identity the line is under the program's own tag.
//
// The facility chooses nothing, since there is one log. LOG_PID adds nothing, since the Logger
// names the program; LOG_CONS, LOG_NDELAY, LOG_ODELAY and LOG_NOWAIT concern the connection to a
// daemon. LOG_PERROR also writes the message to standard error, as glibc's does.
namespace {

// Guards the three below, which openlog() sets while another thread may be logging.
FutexLock syslogLock;

// openlog() keeps the pointer it is given, as POSIX allows, but a copy outlives a caller's buffer.
char identity[64];
int options;
int mask = 0xff;

desktop::base::LogLevel levelOf(int priority) {
  switch (LOG_PRI(priority)) {
  case LOG_EMERG:
  case LOG_ALERT:
  case LOG_CRIT:
  case LOG_ERR:
    return desktop::base::LogLevel::kError;
  case LOG_WARNING:
    return desktop::base::LogLevel::kWarning;
  case LOG_NOTICE:
  case LOG_INFO:
    return desktop::base::LogLevel::kInfo;
  default:
    return desktop::base::LogLevel::kDebug;
  }
}
} // namespace

extern "C" {

void openlog(const char *ident, int option, int facility) {
  (void)facility;

  frg::unique_lock<FutexLock> guard(syslogLock);
  if (ident) {
    strncpy(identity, ident, sizeof(identity) - 1);
    identity[sizeof(identity) - 1] = '\0';
  } else {
    identity[0] = '\0';
  }
  options = option;
}

void closelog(void) {
  frg::unique_lock<FutexLock> guard(syslogLock);
  identity[0] = '\0';
  options = 0;
}

int setlogmask(int newMask) {
  frg::unique_lock<FutexLock> guard(syslogLock);
  int old = mask;
  if (newMask) {
    mask = newMask;
  }
  return old;
}

void vsyslog(int priority, const char *format, va_list arguments) {
  // Saved first, for %m: taking the lock does not touch errno, but nothing here should be trusted
  // not to.
  int saved = errno;

  char tag[sizeof(identity)];
  int optionsNow;
  {
    frg::unique_lock<FutexLock> guard(syslogLock);
    if (!(mask & LOG_MASK(LOG_PRI(priority)))) {
      return;
    }
    memcpy(tag, identity, sizeof(tag));
    optionsNow = options;
  }

  // Formatted here rather than by the logger, since the arguments are needed twice for LOG_PERROR.
  // One trailing newline is dropped, as a syslog daemon drops it: the Logger ends every line
  // itself.
  char message[desktop::base::kMaxLogLength];
  errno = saved;
  vsnprintf(message, sizeof(message), format, arguments);
  size_t length = strlen(message);
  if (length && (message[length - 1] == '\n')) {
    message[--length] = '\0';
  }

  auto level = levelOf(priority);
  if (*tag) {
    desktop::base::logTagged(level, tag, "%s", message);
  } else {
    desktop::base::log(level, "%s", message);
  }

  if (optionsNow & LOG_PERROR) {
    dprintf(STDERR_FILENO, "%s%s%s\n", tag, *tag ? ": " : "", message);
  }

  errno = saved;
}

void syslog(int priority, const char *format, ...) {
  va_list arguments;
  va_start(arguments, format);
  vsyslog(priority, format, arguments);
  va_end(arguments);
}

} // extern "C"

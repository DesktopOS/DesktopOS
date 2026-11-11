/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Kernel interoperability and stubs
 *   Desktop Kernel Core Component
 **********************************************************/
#include <cstdio>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/processor.h>

namespace desktop::kernel {

// noexcept matches llvm-libc's <assert.h>, which marks every entry point __NOEXCEPT. The check goes
// in the panic's own message, which every build prints: asserts stay in production, where DbgPrintf
// compiles away.
extern "C" _Noreturn void __assert_fail(const char *expr, const char *file, unsigned line,
                                        const char *func) noexcept {
  // Room for a template's full name, which says which instantiation's check failed.
  char message[1024];
  snprintf(message, sizeof(message), "Assertion failed: %s (%s: %s: %u)", expr, file, func, line);
  panic(message);
}

extern "C" int __cxa_atexit(void (*func)(void *), void *arg, void *dso) { return 0; }

extern "C" _Noreturn void abort(void) { panic("Abort"); }

// noexcept as above: llvm-libc marks <time.h> entry points __NOEXCEPT, and since C++17 the
// exception specification is part of the function type, so the definition must match.
extern "C" int nanosleep(const struct timespec *req, struct timespec *rem) noexcept {
  if ((req->tv_nsec < 0) || (req->tv_nsec > 999999999) || (req->tv_sec < 0)) {
    return -EINVAL;
  }

  // sleep takes microseconds, and is as late as the calling thread's default slack allows, which is
  // what a program's nanosleep does too.
  uint64_t time = req->tv_sec * 1000000 + req->tv_nsec / 1000;
  sleep(time);
  return 0;
}

extern "C" int __clock_gettime(clockid_t clk_id, struct timespec *tp) noexcept {
  uint64_t microseconds;

  switch (clk_id) {
  case CLOCK_REALTIME:
    microseconds = getRealtimeClock();
    break;

  case CLOCK_MONOTONIC:
  case CLOCK_MONOTONIC_RAW:
  case CLOCK_PROCESS_CPUTIME_ID:
  case CLOCK_THREAD_CPUTIME_ID:
    microseconds = getMonotonicTicks();
    break;

  default:
    return -1;
  }

  tp->tv_sec = microseconds / 1000000;
  tp->tv_nsec = microseconds - tp->tv_sec;
  return 0;
}

extern "C" __typeof(__clock_gettime) clock_gettime __attribute__((weak, alias("__clock_gettime")));
} // namespace desktop::kernel

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Kernel interoperability and stubs
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/kernel.h>

namespace Desktop::Kernel {

// noexcept matches llvm-libc's <assert.h>, which marks every entry point
// __NOEXCEPT. musl's headers did not.
extern "C" Export _Noreturn void __assert_fail(const char *expr, const char *file, unsigned line,
                                               const char *func) noexcept {
  DbgPrintf("Assertion failed: %s (%s: %s: %d)\n", expr, file, func, line);
  Panic("Assertion failure");
}

extern "C" int __cxa_atexit(void (*func)(void *), void *arg, void *dso) { return 0; }

extern "C" _Noreturn void abort(void) { Panic("Abort"); }

// noexcept here for the same reason as __assert_fail above: llvm-libc marks the
// <time.h> entry points __NOEXCEPT, and since C++17 the exception specification
// is part of the function type, so the definition has to carry it too.
extern "C" int nanosleep(const struct timespec *req, struct timespec *rem) noexcept {
  if ((req->tv_nsec < 0) || (req->tv_nsec > 999999999) || (req->tv_sec < 0)) {
    return -EINVAL;
  }

  //
  // Sleep operates in microsecond units.
  //
  uint64_t time = req->tv_sec * 1000000 + req->tv_nsec / 1000;
  Sleep(time, time);
  return 0;
}

extern "C" int __clock_gettime(clockid_t clk_id, struct timespec *tp) noexcept {
  uint64_t microseconds;

  switch (clk_id) {
  case CLOCK_REALTIME:
    microseconds = GetRealtimeClock();
    break;

  case CLOCK_MONOTONIC:
  case CLOCK_MONOTONIC_RAW:
  case CLOCK_PROCESS_CPUTIME_ID:
  case CLOCK_THREAD_CPUTIME_ID:
    microseconds = GetMonotonicTicks();
    break;

  default:
    return -1;
  }

  tp->tv_sec = microseconds / 1000000;
  tp->tv_nsec = microseconds - tp->tv_sec;
  return 0;
}

extern "C" __typeof(__clock_gettime) clock_gettime __attribute__((weak, alias("__clock_gettime")));
} // namespace Desktop::Kernel

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Kernel interoperability and stubs
 *   Desktop Kernel Core Component
 **********************************************************/
#include <__verbose_abort>
#include <cstdarg>
#include <cstdint>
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

// The stack protector's canary, which every function -fstack-protector-strong instruments stores in
// its frame and checks before returning (kernel_flags in meson.build). One for the whole kernel:
// neither triple has a slot for it in per-processor or per-thread state, and the value only has to
// be one an overflow cannot know. This placeholder is replaced from the random generator during
// boot, by seedStackGuard. Used, since nothing in the compiled code refers to it until code
// generation adds the checks.
extern "C" [[gnu::used]] uintptr_t __stack_chk_guard = 0x00000aff0000aa55;

// Where a check that found its canary changed goes. The frame it was in is the caller's, which the
// panic's return addresses start from.
extern "C" [[noreturn, gnu::used, gnu::no_stack_protector]] void __stack_chk_fail() {
  panic("A kernel stack frame was overwritten past its end");
}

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
  tp->tv_nsec = static_cast<long>((microseconds % 1000000) * 1000);
  return 0;
}

extern "C" __typeof(__clock_gettime) clock_gettime __attribute__((weak, alias("__clock_gettime")));
} // namespace desktop::kernel

// What a libc++ hardening check that fails calls, in place of upstream's in verbose_abort.cpp,
// which is weak: the message names the check, the file and the line, and goes in the panic. The
// namespace is opened by hand, since _LIBCPP_BEGIN_NAMESPACE_STD pushes attributes the declaration
// lacks.
namespace std {
inline namespace _LIBCPP_ABI_NAMESPACE {
[[noreturn]] void __libcpp_verbose_abort(const char *format, ...) noexcept {
  char message[512];
  va_list arguments;
  va_start(arguments, format);
  vsnprintf(message, sizeof(message), format, arguments);
  va_end(arguments);
  desktop::kernel::panic(message);
}
} // namespace _LIBCPP_ABI_NAMESPACE
} // namespace std

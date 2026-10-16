/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   libc entry points that need an OS underneath them
 *   Desktop Kernel Core Component
 **********************************************************/
/*
 * llvm-libc supplies the purely computational parts of the C library. These functions only exist in
 * llvm-libc as Linux implementations (src/sched/linux/sched_yield.cpp and
 * src/unistd/linux/sysconf.cpp are syscall wrappers, and fflush only has generic and GPU variants,
 * both needing the __support/File machinery and a write syscall), so the kernel provides them.
 *
 * The pthread functions are in kernel/runtime/pthread.cpp.
 */
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/processor.h>
#include <sched.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

extern "C" {

// A one-microsecond timer wait lets another runnable thread run. The contended paths in
// pthread.cpp use the same primitive.
int sched_yield(void) noexcept {
  desktop::kernel::sleep(1);
  return 0;
}

long sysconf(int name) noexcept {
  switch (name) {
  case _SC_PAGESIZE:
    return 0x1000;

  case _SC_NPROCESSORS_CONF:
  case _SC_NPROCESSORS_ONLN:
    return static_cast<long>(desktop::kernel::processorCount());

  default:
    // Unknown names report "no limit / not supported" rather than an error. The only caller is
    // libc++'s thread::hardware_concurrency, through the processor count above.
    return -1;
  }
}

// There is no environment: llvm-libc's getenv reads the block its Linux startup code captures,
// which is never filled in here. Returning null is the empty-environment answer. libc++'s chrono
// asks for TZ and behaves as on a host with TZ unset.
char *getenv(const char *) noexcept { return nullptr; }

// debugWrite writes straight to the port without buffering, so there is never anything to flush.
// Only libc++'s ostream destructors and ios_base::Init call this.
int fflush(FILE *) noexcept { return 0; }

// Vendor hooks for llvm-libc's baremetal sources. The stdio hooks (__llvm_libc_stdio_read/write and
// the three stream cookies) are in kernel/runtime/interop.cpp.

// libc/src/__support/OSUtil/baremetal/exit.cpp. Only reached from llvm-libc's own unreachable paths
// (such as a bad printf conversion), so it reports a failure rather than shutting down. panic does
// not return, as [[noreturn]] requires.
[[noreturn]] void __llvm_libc_exit(int status) {
  desktop::kernel::panic("llvm-libc called exit");
  __builtin_unreachable();
}

// libc/src/time/baremetal/timespec_get.cpp. libc++'s chrono.cpp uses timespec_get for
// system_clock::now, since __LLVM_LIBC__ makes it define _LIBCPP_HAS_TIMESPEC_GET. getRealtimeClock
// is in microseconds, the same source clock_gettime(CLOCK_REALTIME) uses in
// kernel/kernel/interop.cpp.
bool __llvm_libc_timespec_get_utc(struct timespec *ts) {
  uint64_t microseconds = desktop::kernel::getRealtimeClock();
  ts->tv_sec = static_cast<time_t>(microseconds / 1000000);
  ts->tv_nsec = static_cast<long>((microseconds % 1000000) * 1000);
  return true;
}

} // extern "C"

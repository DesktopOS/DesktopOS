/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   libc entry points that need an OS underneath them
 *   Desktop Kernel Core Component
 **********************************************************/
/*
 * llvm-libc supplies the parts of the C library that are pure computation.
 * These three are the leftovers: each one exists in llvm-libc only as a Linux
 * implementation -- src/sched/linux/sched_yield.cpp and
 * src/unistd/linux/sysconf.cpp are syscall wrappers, and fflush has only the
 * generic and GPU variants, both of which want the __support/File machinery and
 * a write syscall under it.
 *
 * The pthread surface has the same shape but is large enough to live in
 * kernel/runtime/pthread.cpp on its own.
 */
// private/kernel.h rather than muon/kernelbase.h: GetRealtimeClock is internal
// to the kernel and is not part of the exported muon interface.
#include <private/kernel.h>
#include <sched.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

extern "C" {

// Sleep(0) sets a zero-length relative timer and waits on it, which is this
// kernel's cheapest deschedule-and-requeue. The same primitive backs the
// contended paths in pthread.cpp.
int sched_yield(void) noexcept {
  Desktop::Kernel::Sleep(0);
  return 0;
}

int sysconf(int name) noexcept {
  switch (name) {
  case _SC_PAGESIZE:
    return 0x1000;

  case _SC_NPROCESSORS_CONF:
  case _SC_NPROCESSORS_ONLN:
    return static_cast<int>(Desktop::Kernel::ProcessorCount());

  default:
    // Unknown names are "no limit / not supported" rather than an error. The
    // only caller is libc++'s thread::hardware_concurrency, via the processor
    // count above.
    return -1;
  }
}

// There is no environment: llvm-libc's getenv reads the argv/envp block its
// Linux startup code captures, and nothing here ever fills one in. Returning
// null is what a lookup against an empty environment means. libc++ asks for TZ
// from chrono, and takes the same path it would on a host where TZ is unset.
char *getenv(const char *) noexcept { return nullptr; }

// Console->Write goes straight to the device with nothing held back, so there is
// never anything buffered to flush. libc++'s ostream destructors and
// ios_base::Init are the only callers.
int fflush(FILE *) noexcept { return 0; }

//
// Vendor hooks for llvm-libc's baremetal sources. The stdio pair
// (__llvm_libc_stdio_read/write plus the three stream cookies) is in
// kernel/io/interop.cpp, next to the Console object it writes to; these two
// have nowhere more natural to live.
//

// libc/src/__support/OSUtil/baremetal/exit.cpp. Reached only from llvm-libc's
// own unreachable paths -- a bad conversion in printf, say -- so it is a
// failure report rather than a shutdown. Panic does not return, which is what
// [[noreturn]] here promises.
[[noreturn]] void __llvm_libc_exit(int status) {
  Desktop::Kernel::Panic("llvm-libc called exit");
  __builtin_unreachable();
}

// libc/src/time/baremetal/timespec_get.cpp. libc++'s chrono.cpp uses
// timespec_get for system_clock::now, because __LLVM_LIBC__ makes it define
// _LIBCPP_HAS_TIMESPEC_GET. GetRealtimeClock is in microseconds, the same
// source clock_gettime(CLOCK_REALTIME) reads in kernel/kernel/interop.cpp.
bool __llvm_libc_timespec_get_utc(struct timespec *ts) {
  uint64_t microseconds = Desktop::Kernel::GetRealtimeClock();
  ts->tv_sec = static_cast<time_t>(microseconds / 1000000);
  ts->tv_nsec = static_cast<long>((microseconds % 1000000) * 1000);
  return true;
}

} // extern "C"

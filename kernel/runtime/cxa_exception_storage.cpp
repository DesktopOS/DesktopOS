/*
 * Desktop Kernel -- per-thread storage for the Itanium ABI exception globals.
 *
 * Replaces libcxxabi/src/cxa_exception_storage.cpp, which external/meson.build leaves out of
 * libcxxabi_sources. It is the only upstream translation unit this tree substitutes rather than
 * compiles.
 *
 * The globals are each thread's stack of exceptions caught and not yet finished with, and its
 * count of exceptions in flight. libc++abi chooses their storage at compile time:
 *
 *     #if   defined(_LIBCXXABI_HAS_NO_THREADS)   one static global
 *     #elif __has_feature(cxx_thread_local)      static thread_local
 *     #else                                      pthread_key
 *
 * clang reports cxx_thread_local for this target, so upstream uses thread_local, which needs a TLS
 * runtime (a PT_TLS segment, per-thread blocks, FS_BASE pointing at them). The kernel has none, and
 * its pthread keys (runtime/pthread.cpp) hold one value for the whole kernel. Either would leave
 * every thread one stack, and two threads catching at once on different processors would finish
 * with each other's exceptions: one's __cxa_end_catch freed the other's, whose next use read a
 * vtable from freed memory, as the system call fuzzer found.
 *
 * So each kernel thread holds a pointer to its own (currentExceptionGlobals), allocated on its
 * first throw and freed with the thread. An interrupt or deferred call that throws uses the
 * globals of the thread it interrupted, which is sound: it catches before returning, so its entries
 * are pushed and popped above the thread's own. Before the first thread runs, the boot processor
 * alone throws, and uses a static set.
 *
 * On a submodule update, check the __cxa_eh_globals layout in libcxxabi/src/cxa_exception.h, since
 * this file allocates it by size.
 */

#include "cxa_exception.h"
#include "fallback_malloc.h"

#include "abort_message.h"

// Defined in process/thread.cpp and declared in kernel/process.h, which this archive cannot
// include: it is compiled once for both build modes, and Thread's layout is the mode's.
namespace desktop::kernel {
void **currentExceptionGlobals();
void freeExceptionGlobals(void *globals);
} // namespace desktop::kernel

namespace __cxxabiv1 {
namespace {

__cxa_eh_globals BootGlobals;

} // namespace

extern "C" {

__cxa_eh_globals *__cxa_get_globals() {
  auto *slot = desktop::kernel::currentExceptionGlobals();
  if (!slot) {
    return &BootGlobals;
  }

  // First throw on this thread. __calloc_with_fallback rather than calloc because this runs on the
  // throw path, where the heap may be what failed.
  if (!*slot) {
    *slot = __calloc_with_fallback(1, sizeof(__cxa_eh_globals));
    if (!*slot) {
      __abort_message("cannot allocate __cxa_eh_globals");
    }
  }
  return static_cast<__cxa_eh_globals *>(*slot);
}

// Null if this thread has not thrown, an Itanium ABI extension libc++abi relies on in several
// places.
__cxa_eh_globals *__cxa_get_globals_fast() {
  auto *slot = desktop::kernel::currentExceptionGlobals();
  return slot ? static_cast<__cxa_eh_globals *>(*slot) : &BootGlobals;
}

} // extern "C"
} // namespace __cxxabiv1

namespace desktop::kernel {
void freeExceptionGlobals(void *globals) { __cxxabiv1::__free_with_fallback(globals); }
} // namespace desktop::kernel

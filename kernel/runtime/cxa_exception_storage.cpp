/*
 * Desktop Kernel -- per-thread storage for the Itanium ABI exception globals.
 *
 * Replaces libcxxabi/src/cxa_exception_storage.cpp, which external/meson.build leaves out of
 * libcxxabi_sources. It is the only upstream translation unit this tree substitutes rather than
 * compiles.
 *
 * libc++abi chooses its storage at compile time:
 *
 *     #if   defined(_LIBCXXABI_HAS_NO_THREADS)   one static global
 *     #elif __has_feature(cxx_thread_local)      static thread_local
 *     #else                                      pthread_key
 *
 * clang reports cxx_thread_local for this target, so upstream uses thread_local, which needs a TLS
 * runtime (a PT_TLS segment, per-thread blocks, FS_BASE pointing at them). The kernel has none, so
 * the first throw would page fault.
 *
 * No flag makes __has_feature(cxx_thread_local) false, so the options were to patch libc++abi,
 * implement kernel TLS, or provide these two functions here. This is a transcription of upstream's
 * own pthread_key fallback (the #else branch), so it has the same semantics, including the
 * documented extension that __cxa_get_globals_fast returns null before the first __cxa_get_globals.
 *
 * If kernel TLS is implemented, delete this file and restore cxa_exception_storage.cpp to the
 * source list; nothing else refers to it. On a submodule update, check the __cxa_eh_globals layout
 * in libcxxabi/src/cxa_exception.h, since this file allocates it by size.
 */

#include "cxa_exception.h"
#include "fallback_malloc.h"

#include <__thread/support.h>

#include "abort_message.h"

namespace __cxxabiv1 {
namespace {

std::__libcpp_tls_key key_;
constinit std::__libcpp_exec_once_flag flag_ = _LIBCPP_EXEC_ONCE_INITIALIZER;

void _LIBCPP_TLS_DESTRUCTOR_CC destruct(void *p) {
  __free_with_fallback(p);
  if (std::__libcpp_tls_set(key_, nullptr) != 0) {
    __abort_message("cannot zero out thread value for __cxa_get_globals()");
  }
}

void construct() {
  if (std::__libcpp_tls_create(&key_, destruct) != 0) {
    __abort_message("cannot create thread specific key for __cxa_get_globals()");
  }
}

} // namespace

extern "C" {

__cxa_eh_globals *__cxa_get_globals() {
  __cxa_eh_globals *retVal = __cxa_get_globals_fast();

  // First call on this thread. __calloc_with_fallback rather than calloc because this runs on the
  // throw path, where the heap may be what failed.
  if (retVal == nullptr) {
    retVal = static_cast<__cxa_eh_globals *>(__calloc_with_fallback(1, sizeof(__cxa_eh_globals)));
    if (retVal == nullptr) {
      __abort_message("cannot allocate __cxa_eh_globals");
    }
    if (std::__libcpp_tls_set(key_, retVal) != 0) {
      __abort_message("std::__libcpp_tls_set failure in __cxa_get_globals()");
    }
  }
  return retVal;
}

// Returns null if __cxa_get_globals() has not been called. libc++abi relies on this Itanium ABI
// extension in several places.
__cxa_eh_globals *__cxa_get_globals_fast() {
  if (std::__libcpp_execute_once(&flag_, construct) != 0) {
    __abort_message("execute once failure in __cxa_get_globals_fast()");
  }
  return static_cast<__cxa_eh_globals *>(std::__libcpp_tls_get(key_));
}

} // extern "C"
} // namespace __cxxabiv1

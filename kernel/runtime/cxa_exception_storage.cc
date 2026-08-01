/*
 * Desktop Kernel -- per-thread storage for the Itanium ABI exception globals.
 *
 * This file replaces libcxxabi/src/cxa_exception_storage.cpp, which is
 * deliberately left out of libcxxabi_sources in external/meson.build. It is
 * the one upstream translation unit this tree substitutes rather than
 * compiles, so the reasoning is worth stating in full.
 *
 * libc++abi picks its storage strategy at compile time:
 *
 *     #if   defined(_LIBCXXABI_HAS_NO_THREADS)   one static global
 *     #elif __has_feature(cxx_thread_local)      static thread_local
 *     #else                                      pthread_key
 *
 * clang reports cxx_thread_local for this target, so upstream lands on
 * thread_local. That requires a TLS runtime: a PT_TLS segment, a per-thread
 * block, and FS_BASE pointing at it. This kernel has none of that -- the only
 * thread_local in the entire image was the one on the line above, and reaching
 * it page-faulted on the first throw, during driver loading. libc++abi 8 had
 * no such branch and always took the pthread_key path, which is why exceptions
 * worked before the version bump and stopped afterwards.
 *
 * The middle branch cannot be switched off from the command line -- there is
 * no flag that makes __has_feature(cxx_thread_local) false -- so the choice
 * was to patch libc++abi, to implement kernel TLS, or to provide these two
 * functions ourselves. This is the third. It is a transcription of upstream's
 * own pthread_key fallback (the #else branch), not a new design, so it
 * inherits that path's semantics exactly, including the documented extension
 * that __cxa_get_globals_fast returns null before the first __cxa_get_globals.
 *
 * If kernel TLS is implemented later, delete this file and put
 * cxa_exception_storage.cpp back in the source list; nothing else refers to
 * it. Until then, the thing to watch on a submodule bump is the __cxa_eh_globals
 * layout in libcxxabi/src/cxa_exception.h, which this file allocates by size.
 */

#include "cxa_exception.h"
#include "fallback_malloc.h"

#include <__thread/support.h>

#include "abort_message.h"

namespace __cxxabiv1 {
namespace {

std::__libcpp_tls_key key_;
constinit std::__libcpp_exec_once_flag flag_ = _LIBCPP_EXEC_ONCE_INITIALIZER;

void _LIBCPP_TLS_DESTRUCTOR_CC destruct_(void *p) {
  __free_with_fallback(p);
  if (std::__libcpp_tls_set(key_, nullptr) != 0) {
    __abort_message("cannot zero out thread value for __cxa_get_globals()");
  }
}

void construct_() {
  if (std::__libcpp_tls_create(&key_, destruct_) != 0) {
    __abort_message("cannot create thread specific key for __cxa_get_globals()");
  }
}

} // namespace

extern "C" {

__cxa_eh_globals *__cxa_get_globals() {
  __cxa_eh_globals *retVal = __cxa_get_globals_fast();

  // First call on this thread. __calloc_with_fallback rather than calloc
  // because this runs on the throw path, where the heap may already be the
  // thing that failed.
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

// Reliably returns null if not preceded by a call to __cxa_get_globals(). That
// is an extension to the Itanium ABI which libc++abi itself relies on in
// several places, so it must be preserved here.
__cxa_eh_globals *__cxa_get_globals_fast() {
  if (std::__libcpp_execute_once(&flag_, construct_) != 0) {
    __abort_message("execute once failure in __cxa_get_globals_fast()");
  }
  return static_cast<__cxa_eh_globals *>(std::__libcpp_tls_get(key_));
}

} // extern "C"
} // namespace __cxxabiv1

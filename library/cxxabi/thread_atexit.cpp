/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Thread-local destructor registration
 *   Desktop C++ Runtime ABI
 **********************************************************/

// Thread-local destructor registration for the generic ELF target. Upstream libc++abi gates
// this entry point on named operating systems, so the port forwards it to mlibc's
// __cxa_thread_atexit_impl. mlibc runs the registered destructors during thread exit.
// Keep default visibility: dynamic executables resolve this symbol from libbase.so.
extern "C" {
int __cxa_thread_atexit_impl(void (*destructor)(void *), void *object, void *dsoHandle);

[[gnu::visibility("default")]] int __cxa_thread_atexit(void (*destructor)(void *), void *object,
                                                       void *dsoHandle) throw() {
  return __cxa_thread_atexit_impl(destructor, object, dsoHandle);
}
}

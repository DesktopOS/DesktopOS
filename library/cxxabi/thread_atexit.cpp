/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Thread-local destructor registration
 *   Desktop C++ Runtime ABI
 **********************************************************/

// What the compiler emits a call to for every thread_local with a non-trivial destructor, and the
// one libc++abi entry point this target does not get from upstream's own source.
//
// libcxxabi/src/cxa_thread_atexit.cpp defines it inside
//
//     #if defined(__linux__) || defined(__Fuchsia__)
//
// and this build targets x86_64-pc-elf, so the file compiles to nothing at all. It is the same
// shape of gate as the one libunwind's AddressSpace.hpp used to have -- a check for a named
// operating system standing in for a check for a capability -- and the answer is the same: the
// submodule is not patched, and what it leaves out is supplied here.
//
// Upstream has two implementations behind that gate. The one taken here is the branch it uses when
// the C library provides __cxa_thread_atexit_impl, which mlibc does
// (options/internal/generic/threads.cpp): the registration goes in the calling thread's control
// block and mlibc runs it from thread_exit, before the thread is gone. The other branch is a
// fallback built on a pthread key, which exists for C libraries that offer nothing better and would
// run these destructors later than the standard wants.
//
// Declared rather than included: <cxxabi.h> does not declare either of these, both being ABI
// entry points that a program reaches only through the compiler.
//
// The visibility is not decoration. This library is compiled -fvisibility=hidden, and upstream's
// own sources escape that by annotating themselves with _LIBCXXABI_FUNC_VIS -- which is what
// base.map means when it says libc++abi already exports what it means to. A file that does not
// annotate itself is hidden, and a hidden __cxa_thread_atexit is one a dynamically linked program
// cannot reach: its first thread_local destructor would fail to resolve against libbase.so.
extern "C" {
int __cxa_thread_atexit_impl(void (*destructor)(void *), void *object, void *dsoHandle);

[[gnu::visibility("default")]] int __cxa_thread_atexit(void (*destructor)(void *), void *object,
                                                       void *dsoHandle) throw() {
  return __cxa_thread_atexit_impl(destructor, object, dsoHandle);
}
}

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Thread pointer layout
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <mlibc/tcb.hpp>

// Where the thread pointer goes, given the control block it belongs to. The two are not the same
// address on every architecture, and mlibc hands both its TcbSet sysdep and __rtld_allocateTcb the
// control block -- so this is the one place the difference is written down, and both callers go
// through it rather than each carrying its own arithmetic.
//
// x86_64 is thread local storage variant II: the thread pointer is the address of the control block
// itself and the thread local blocks sit below it, so every offset the loader assigned is negative
// from here and there is nothing to add. Adding sizeof(Tcb) as a variant I port does would put
// %fs:0 past the self pointer and every thread local access one block out.
namespace desktop::base {

inline void *threadPointerFor(Tcb *block) { return block; }
} // namespace desktop::base

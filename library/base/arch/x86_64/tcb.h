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

// Whether the thread-local blocks are above the thread pointer or below it, which is the other half
// of the same fact and is what decides where a control block goes in the allocation that holds
// both.
constexpr bool kTlsAboveThreadPointer = false;

inline void *threadPointerFor(Tcb *block) { return block; }

// And back again, which is what places a control block once the thread pointer has been chosen. The
// thread pointer is what gets placed rather than the block, because every offset the loader
// assigned is measured from it.
inline Tcb *blockAtThreadPointer(void *pointer) { return static_cast<Tcb *>(pointer); }
} // namespace desktop::base

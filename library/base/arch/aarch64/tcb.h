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
// AArch64 is thread local storage variant I: the thread pointer is below the thread local blocks
// rather than above them, and the control block sits between the two, ending TP_TCB_OFFSET bytes
// past the thread pointer. mlibc::get_current_tcb() reads `tp + TP_TCB_OFFSET - sizeof(Tcb)`, so
// this is that same arrangement seen from the other side and the two have to agree exactly: a
// control block found one field out is a stack canary compared against the wrong word and a mutex
// that records the wrong thread as its holder.
namespace desktop::base {

// Whether the thread-local blocks are above the thread pointer or below it, which is the other half
// of the same fact and is what decides where a control block goes in the allocation that holds
// both.
constexpr bool kTlsAboveThreadPointer = true;

inline void *threadPointerFor(Tcb *block) {
  return reinterpret_cast<char *>(block) + sizeof(Tcb) - TP_TCB_OFFSET;
}

// And back again, which is what places a control block once the thread pointer has been chosen. The
// thread pointer is what gets placed rather than the block, because every offset the loader
// assigned is measured from it and is only aligned as the object asked if the pointer is.
inline Tcb *blockAtThreadPointer(void *pointer) {
  return reinterpret_cast<Tcb *>(static_cast<char *>(pointer) + TP_TCB_OFFSET - sizeof(Tcb));
}
} // namespace desktop::base

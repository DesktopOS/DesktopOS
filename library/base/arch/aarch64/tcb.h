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

inline void *threadPointerFor(Tcb *block) {
  return reinterpret_cast<char *>(block) + sizeof(Tcb) - TP_TCB_OFFSET;
}
} // namespace desktop::base

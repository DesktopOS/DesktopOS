/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Thread pointer layout
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include "tcb.inc"
#include <mlibc/tcb.hpp>

// The thread pointer for a given control block. The two addresses differ on some architectures, and
// mlibc passes the control block to both its TcbSet sysdep and __rtld_allocateTcb, so both go
// through this function.
//
// AArch64 uses TLS variant I: the thread pointer is below the thread-local blocks, with the control
// block between them, ending TP_TCB_OFFSET bytes past the thread pointer. mlibc::get_current_tcb()
// reads `tp + TP_TCB_OFFSET - sizeof(Tcb)`, and this must agree exactly; a control block found one
// field off compares the stack canary against the wrong word and records the wrong owner in
// mutexes.
namespace desktop::base {
static_assert(static_cast<ptrdiff_t>(offsetof(Tcb, dtvSize)) -
                  static_cast<ptrdiff_t>(sizeof(Tcb) - TP_TCB_OFFSET) ==
              DESKTOP_TLS_VECTOR_SIZE);
static_assert(static_cast<ptrdiff_t>(offsetof(Tcb, dtvPointers)) -
                  static_cast<ptrdiff_t>(sizeof(Tcb) - TP_TCB_OFFSET) ==
              DESKTOP_TLS_VECTOR);

// Whether the thread-local blocks are above or below the thread pointer, which decides where the
// control block goes in the allocation holding both.
constexpr bool kTlsAboveThreadPointer = true;

inline void *threadPointerFor(Tcb *block) {
  return reinterpret_cast<char *>(block) + sizeof(Tcb) - TP_TCB_OFFSET;
}

// The inverse, used to place the control block once the thread pointer is chosen. The thread
// pointer is placed rather than the block, since every offset the loader assigned is relative to it
// and is only aligned as requested if the pointer is.
inline Tcb *blockAtThreadPointer(void *pointer) {
  return reinterpret_cast<Tcb *>(static_cast<char *>(pointer) + TP_TCB_OFFSET - sizeof(Tcb));
}
} // namespace desktop::base

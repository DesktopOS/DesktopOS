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
// x86_64 uses TLS variant II: the thread pointer is the control block's address and the
// thread-local blocks lie below it, so every loader-assigned offset is negative and nothing is
// added. Adding sizeof(Tcb) as variant I does would put %fs:0 past the self pointer and shift every
// thread-local access by one block.
namespace desktop::base {
static_assert(static_cast<ptrdiff_t>(offsetof(Tcb, dtvSize)) - static_cast<ptrdiff_t>(0) ==
              DESKTOP_TLS_VECTOR_SIZE);
static_assert(static_cast<ptrdiff_t>(offsetof(Tcb, dtvPointers)) - static_cast<ptrdiff_t>(0) ==
              DESKTOP_TLS_VECTOR);

// Whether the thread-local blocks are above or below the thread pointer, which decides where the
// control block goes in the allocation holding both.
constexpr bool kTlsAboveThreadPointer = false;

inline void *threadPointerFor(Tcb *block) { return block; }

// The inverse, used to place the control block once the thread pointer is chosen. The thread
// pointer is placed rather than the block, since every offset the loader assigned is relative to
// it.
inline Tcb *blockAtThreadPointer(void *pointer) { return static_cast<Tcb *>(pointer); }
} // namespace desktop::base

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Process entry point
 *   Desktop Base Library
 **********************************************************/

// An object without .note.GNU-stack is assumed to need an executable stack, and one such object makes
// the whole image's stack executable. The compiler emits the note for C++ translation units; assembly
// must declare it explicitly.
.section .note.GNU-stack,"",@progbits

.text
.extern main
.extern __mlibc_entry

.global _start
.type _start,@function
_start:
    // The process's outermost frame. Marking the return address undefined stops an unwinder here,
    // where it finds this frame by the index of unwind tables; with no table for it at all, libunwind
    // would search the whole program's .eh_frame for one at the end of every backtrace.
    .cfi_startproc
    .cfi_undefined x30

    // sp is the System V initial stack the kernel laid out in Process::buildEntryStack: the
    // argument count, the argument and environment vectors, and the auxiliary vector. It is passed
    // on unchanged, since the C library reads all of it.
    //
    // It is not realigned: the kernel provides it 16-byte aligned, and rounding it down would cut
    // into the vectors.
    mov x0, sp
    adrp x1, main
    add x1, x1, #:lo12:main

    // A null frame pointer and no link register stop a debugger from walking past the entry point
    // into the zeroed stack behind it.
    mov x29, xzr
    mov x30, xzr

    bl __mlibc_entry

    // Not reached: __mlibc_entry calls exit with main's return value. The link register was cleared
    // above, so there is nowhere to return to.
    brk #0
    .cfi_endproc

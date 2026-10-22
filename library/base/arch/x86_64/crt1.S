/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Process entry point
 *   Desktop Base Library
 **********************************************************/
.intel_syntax noprefix

# An object without .note.GNU-stack is assumed to need an executable stack, and one such object makes
# the whole image's stack executable. The compiler emits the note for C++ translation units; assembly
# must declare it explicitly.
.section .note.GNU-stack,"",@progbits

.text
.extern main
.extern __mlibc_entry

.global _start
.type _start,@function
_start:
    # The process's outermost frame. Marking the return address undefined stops an unwinder here,
    # where it finds this frame by the index of unwind tables; with no table for it at all, libunwind
    # would search the whole program's .eh_frame for one at the end of every backtrace.
    .cfi_startproc
    .cfi_undefined rip

    # rsp is the System V initial stack the kernel laid out in Process::buildEntryStack: the
    # argument count, the argument and environment vectors, and the auxiliary vector. It is passed
    # on unchanged, since the C library reads all of it.
    #
    # It is not realigned: the kernel provides it 16-byte aligned, and rounding it down would cut
    # into the vectors.
    mov rdi, rsp
    lea rsi, [rip + main]

    # A null frame pointer stops a debugger from walking past the entry point into the zeroed stack
    # behind it.
    xor rbp, rbp

    call __mlibc_entry

    # Not reached: __mlibc_entry calls exit with main's return value. There is no return address to
    # use if it did return.
    ud2
    .cfi_endproc

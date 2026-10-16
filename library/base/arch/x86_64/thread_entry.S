/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Thread entry point
 *   Desktop Base Library
 **********************************************************/
.intel_syntax noprefix

# An object without .note.GNU-stack is assumed to need an executable stack, and one such object makes
# the whole image's stack executable. The compiler emits the note for C++ translation units; assembly
# must declare it explicitly.
.section .note.GNU-stack,"",@progbits

.text
.extern __mlibc_enter_thread

.global __mlibc_start_thread
.type __mlibc_start_thread,@function
__mlibc_start_thread:
    # Entry point of a thread created by the Clone sysdep, reached through the kernel's ordinary
    # trap return with rsp at the stack PrepareStack laid out. threadCreate would pass its argument
    # in rdi, but three values are needed, so all three come from the stack and the register
    # argument is unused.
    #
    # A null frame pointer and an undefined return address: this is the thread's outermost frame,
    # and since user code has unwind tables, an uncaught exception unwinds up to here. Marking the
    # return address undefined stops the unwinder rather than letting it read the stack below.
    .cfi_startproc
    .cfi_undefined rip
    xor rbp, rbp

    # Pushed by PrepareStack in reverse order. Three words also keep rsp 16-byte aligned at the
    # call below: the stack top is aligned, three pushes leave it 8 past a boundary, and the pops
    # restore it.
    pop rdi
    pop rsi
    pop rdx

    call __mlibc_enter_thread

    # Not reached: __mlibc_enter_thread ends the thread through the ThreadExit sysdep. There is no
    # return address to use if it did return.
    ud2
    .cfi_endproc

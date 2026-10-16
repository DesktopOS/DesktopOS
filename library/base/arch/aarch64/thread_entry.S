/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Thread entry point
 *   Desktop Base Library
 **********************************************************/

// An object without .note.GNU-stack is assumed to need an executable stack, and one such object
// makes the whole image's stack executable. The compiler emits the note for C++ translation units;
// assembly must declare it explicitly.
.section .note.GNU-stack,"",@progbits

.text
.extern __mlibc_enter_thread

.global __mlibc_start_thread
.type __mlibc_start_thread,@function
__mlibc_start_thread:
    // Entry point of a thread created by the Clone sysdep, reached through the kernel's ordinary
    // trap return with sp at the stack PrepareStack laid out. threadCreate would pass its argument
    // in x0, but three values are needed, so all three come from the stack and the register
    // argument is unused.
    //
    // A null frame pointer and an undefined return address: this is the thread's outermost frame,
    // and since user code has unwind tables, an uncaught exception unwinds up to here. Marking the
    // return address undefined stops the unwinder rather than letting it read the stack below.
    .cfi_startproc
    .cfi_undefined x30
    mov x29, xzr

    // Written by PrepareStack, which reserves four words rather than the three it uses: the stack
    // pointer must stay 16-byte aligned, and SCTLR_EL1.SA faults on a misaligned one as soon as it
    // is used. x86-64 uses three because nothing there checks.
    ldp x0, x1, [sp]
    ldr x2, [sp, #16]
    add sp, sp, #32

    bl __mlibc_enter_thread

    // Not reached: __mlibc_enter_thread ends the thread through the ThreadExit sysdep. There is no
    // return address to use if it did return.
    brk #0
    .cfi_endproc

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Thread entry point
 *   Desktop Base Library
 **********************************************************/

// An object with no .note.GNU-stack is taken to want an executable stack, and one such object makes
// the whole image's stack executable. The compiler emits this for the C++ translation units; an
// assembly one has to say so itself.
.section .note.GNU-stack,"",@progbits

.text
.extern __mlibc_enter_thread

.global __mlibc_start_thread
.type __mlibc_start_thread,@function
__mlibc_start_thread:
    // Where a thread created by the Clone sysdep begins, entered by the kernel's ordinary trap
    // return with sp holding the stack the PrepareStack sysdep laid out. Nothing is in a register:
    // threadCreate would put its argument in x0, but three values have to arrive and only one
    // register does, so all three come off the stack and the argument goes unused.
    //
    // A null frame pointer and no unwind information for the return address: this is the outermost
    // frame of the thread, and user mode is compiled with unwind tables, so an exception that
    // nothing catches really does walk up to here. Saying the return address is undefined is what
    // stops the unwinder rather than letting it read the stack below.
    .cfi_startproc
    .cfi_undefined x30
    mov x29, xzr

    // Written by PrepareStack, which reserves four words rather than the three it uses: the stack
    // pointer has to stay a multiple of sixteen, and SCTLR_EL1.SA faults on one that is not the
    // moment it is used. x86-64 gets away with three because nothing there checks.
    ldp x0, x1, [sp]
    ldr x2, [sp, #16]
    add sp, sp, #32

    bl __mlibc_enter_thread

    // Not reached: __mlibc_enter_thread ends the thread through the ThreadExit sysdep. There is no
    // return address here for it to use if it ever did return.
    brk #0
    .cfi_endproc

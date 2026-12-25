/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A copy that recovers from a page its pager fails
 *   Desktop Base Library
 **********************************************************/

// An object without .note.GNU-stack is assumed to need an executable stack, and one such object
// makes the whole image's stack executable. The compiler emits the note for C++ translation units;
// assembly must declare it explicitly.
.section .note.GNU-stack,"",@progbits

.text

// Copies x2 bytes from x1 to x0, which do not overlap: small copies with overlapping loads and
// stores, and larger ones 64 bytes at a time, to a destination aligned to 16. Returns zeroes in x0
// and x1, a CopyFault (mapped.cpp) of no fault. w3 asks for a copy past the cache, which only
// x86-64 makes.
//
// Written by hand because the kernel resumes a thread at __desktop_copyRecovery from any load or
// store here (exceptionSetRecovery in exception.h), leaving every register but x0 and x1 as it was.
// So nothing here may touch the stack or a register the caller expects back.
.global __desktop_copyRecoverable
.hidden __desktop_copyRecoverable
.type __desktop_copyRecoverable,@function
.balign 64
__desktop_copyRecoverable:
    .cfi_startproc
    // The ends of the source and of the destination.
    add x4, x1, x2
    add x5, x0, x2
    cmp x2, #16
    b.lo .Lsmall
    cmp x2, #128
    b.hi .Llarge
    cmp x2, #32
    b.hi .Lover32

    // 16 to 32 bytes: the first and last 16.
    ldr q0, [x1]
    ldur q1, [x4, #-16]
    str q0, [x0]
    stur q1, [x5, #-16]
    mov x0, xzr
    mov x1, xzr
    ret

    // 33 to 128 bytes: the first and last 32, and with more than 64, the 32 inside each.
.Lover32:
    ldp q0, q1, [x1]
    ldp q2, q3, [x4, #-32]
    cmp x2, #64
    b.ls .Lfour
    ldp q4, q5, [x1, #32]
    ldp q6, q7, [x4, #-64]
    stp q4, q5, [x0, #32]
    stp q6, q7, [x5, #-64]
.Lfour:
    stp q0, q1, [x0]
    stp q2, q3, [x5, #-32]
    mov x0, xzr
    mov x1, xzr
    ret

    // The first 64 bytes as they lie, then 64 at a time from the last address at or before their end
    // that is aligned to 16 in the destination (x8, and x9 in the source), and the last 64 as they
    // lie, which start at x10 in the destination.
.Llarge:
    ldp q0, q1, [x1]
    ldp q2, q3, [x1, #32]
    stp q0, q1, [x0]
    stp q2, q3, [x0, #32]
    and x7, x0, #15
    sub x8, x0, x7
    sub x9, x1, x7
    add x8, x8, #64
    add x9, x9, #64
    sub x10, x5, #64

    .balign 32
.Lloop:
    ldp q0, q1, [x9]
    ldp q2, q3, [x9, #32]
    add x9, x9, #64
    stp q0, q1, [x8]
    stp q2, q3, [x8, #32]
    add x8, x8, #64
    cmp x8, x10
    b.ls .Lloop

    ldp q0, q1, [x4, #-64]
    ldp q2, q3, [x4, #-32]
    stp q0, q1, [x5, #-64]
    stp q2, q3, [x5, #-32]
    mov x0, xzr
    mov x1, xzr
    ret

    // Under 16 bytes: the first and last of the largest size that fits, which overlap.
.Lsmall:
    cmp x2, #8
    b.lo .Lunder8
    ldr x6, [x1]
    ldur x7, [x4, #-8]
    str x6, [x0]
    stur x7, [x5, #-8]
    mov x0, xzr
    mov x1, xzr
    ret
.Lunder8:
    cmp x2, #4
    b.lo .Lunder4
    ldr w6, [x1]
    ldur w7, [x4, #-4]
    str w6, [x0]
    stur w7, [x5, #-4]
    mov x0, xzr
    mov x1, xzr
    ret
.Lunder4:
    cbz x2, .Lnone
    ldrb w6, [x1]
    ldurb w7, [x4, #-1]
    cmp x2, #3
    b.lo .Lends
    ldrb w8, [x1, #1]
    strb w8, [x0, #1]
.Lends:
    strb w6, [x0]
    sturb w7, [x5, #-1]
.Lnone:
    mov x0, xzr
    mov x1, xzr
    ret
.size __desktop_copyRecoverable, . - __desktop_copyRecoverable

// Where the kernel resumes a copy one of whose pages could not be had, with the reason in x0 and
// the address in x1, which are returned to its caller as they are.
.global __desktop_copyRecovery
.hidden __desktop_copyRecovery
.type __desktop_copyRecovery,@function
__desktop_copyRecovery:
    ret
    .cfi_endproc
.size __desktop_copyRecovery, . - __desktop_copyRecovery

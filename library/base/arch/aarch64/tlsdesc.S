/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Thread local storage descriptors
 *   Desktop Base Library
 **********************************************************/

// An object without .note.GNU-stack is assumed to need an executable stack, and one such object makes
// the whole image's stack executable. The compiler emits the note for C++ translation units; assembly
// must declare it explicitly.
.section .note.GNU-stack,"",@progbits

#include "tcb.inc"

.text

// Static AArch64 TLS descriptor resolver. x0 points to the two-word descriptor;
// return its precomputed thread-pointer offset from the second word.
// The TLS descriptor convention preserves every register except x0.
.global __desktop_tlsdesc_static
.type __desktop_tlsdesc_static,@function
__desktop_tlsdesc_static:
    ldr x0, [x0, #8]
    ret
.size __desktop_tlsdesc_static, . - __desktop_tlsdesc_static

// A C call may clobber integer and vector registers that the TLSDESC ABI preserves.
// Save all of them (including the upper halves of v8-v15) and NZCV before resolving.
.global __desktop_tlsdesc_dynamic
.type __desktop_tlsdesc_dynamic,@function
__desktop_tlsdesc_dynamic:
    .cfi_startproc
    // The common path uses only three scratch registers and never calls into C.
    stp x1, x2, [sp, #-32]!
    .cfi_def_cfa_offset 32
    str x3, [sp, #16]
    mrs x3, nzcv
    ldr x1, [x0, #8]
    ldr x0, [x1]
    mrs x2, tpidr_el0
    ldur x2, [x2, #DESKTOP_TLS_VECTOR_SIZE]
    cmp x0, x2
    b.hs .Ltls_slow
    mrs x2, tpidr_el0
    ldur x2, [x2, #DESKTOP_TLS_VECTOR]
    ldr x2, [x2, x0, lsl #3]
    cbz x2, .Ltls_slow
    ldr x0, [x1, #8]
    add x0, x0, x2
    mrs x2, tpidr_el0
    sub x0, x0, x2
    msr nzcv, x3
    ldr x3, [sp, #16]
    ldp x1, x2, [sp], #32
    .cfi_def_cfa_offset 0
    ret
.Ltls_slow:
    .cfi_def_cfa_offset 32
    mov x0, x1
    msr nzcv, x3
    ldr x3, [sp, #16]
    ldp x1, x2, [sp], #32
    .cfi_def_cfa_offset 0
    sub sp, sp, #768
    .cfi_def_cfa_offset 768
    stp x1, x2, [sp, #0]
    stp x3, x4, [sp, #16]
    stp x5, x6, [sp, #32]
    stp x7, x8, [sp, #48]
    stp x9, x10, [sp, #64]
    stp x11, x12, [sp, #80]
    stp x13, x14, [sp, #96]
    stp x15, x16, [sp, #112]
    stp x17, x18, [sp, #128]
    stp x19, x20, [sp, #144]
    stp x21, x22, [sp, #160]
    stp x23, x24, [sp, #176]
    stp x25, x26, [sp, #192]
    stp x27, x28, [sp, #208]
    stp x29, x30, [sp, #224]
    .cfi_offset 30, -536
    stp q0, q1, [sp, #240]
    stp q2, q3, [sp, #272]
    stp q4, q5, [sp, #304]
    stp q6, q7, [sp, #336]
    stp q8, q9, [sp, #368]
    stp q10, q11, [sp, #400]
    stp q12, q13, [sp, #432]
    stp q14, q15, [sp, #464]
    stp q16, q17, [sp, #496]
    stp q18, q19, [sp, #528]
    stp q20, q21, [sp, #560]
    stp q22, q23, [sp, #592]
    stp q24, q25, [sp, #624]
    stp q26, q27, [sp, #656]
    stp q28, q29, [sp, #688]
    stp q30, q31, [sp, #720]
    mrs x1, nzcv
    str x1, [sp, #752]
    ldp x0, x1, [x0]
    bl __desktop_tlsAddress
    mrs x1, tpidr_el0
    sub x0, x0, x1
    ldr x1, [sp, #752]
    msr nzcv, x1
    ldp q0, q1, [sp, #240]
    ldp q2, q3, [sp, #272]
    ldp q4, q5, [sp, #304]
    ldp q6, q7, [sp, #336]
    ldp q8, q9, [sp, #368]
    ldp q10, q11, [sp, #400]
    ldp q12, q13, [sp, #432]
    ldp q14, q15, [sp, #464]
    ldp q16, q17, [sp, #496]
    ldp q18, q19, [sp, #528]
    ldp q20, q21, [sp, #560]
    ldp q22, q23, [sp, #592]
    ldp q24, q25, [sp, #624]
    ldp q26, q27, [sp, #656]
    ldp q28, q29, [sp, #688]
    ldp q30, q31, [sp, #720]
    ldp x1, x2, [sp, #0]
    ldp x3, x4, [sp, #16]
    ldp x5, x6, [sp, #32]
    ldp x7, x8, [sp, #48]
    ldp x9, x10, [sp, #64]
    ldp x11, x12, [sp, #80]
    ldp x13, x14, [sp, #96]
    ldp x15, x16, [sp, #112]
    ldp x17, x18, [sp, #128]
    ldp x19, x20, [sp, #144]
    ldp x21, x22, [sp, #160]
    ldp x23, x24, [sp, #176]
    ldp x25, x26, [sp, #192]
    ldp x27, x28, [sp, #208]
    ldp x29, x30, [sp, #224]
    add sp, sp, #768
    .cfi_def_cfa_offset 0
    ret
    .cfi_endproc
.size __desktop_tlsdesc_dynamic, . - __desktop_tlsdesc_dynamic

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Thread local storage descriptors
 *   Desktop Base Library
 **********************************************************/
.intel_syntax noprefix

// An object without .note.GNU-stack is assumed to need an executable stack, and one such object makes
// the whole image's stack executable. The compiler emits the note for C++ translation units; assembly
// must declare it explicitly.
.section .note.GNU-stack,"",@progbits

#include "tcb.inc"

.text

// Static x86-64 TLS descriptor resolver for a descriptor targeting a startup module.
// The default compiler model uses module-and-offset accesses; objects can also request descriptors.
//
// rax points to the two-word descriptor; return its precomputed thread-pointer offset from the
// second word in rax. The TLS descriptor convention preserves every other register.
.global __desktop_tlsdesc_static
.type __desktop_tlsdesc_static,@function
__desktop_tlsdesc_static:
    mov rax, [rax + 8]
    ret
.size __desktop_tlsdesc_static, . - __desktop_tlsdesc_static

// Preserve the descriptor ABI across the ordinary C call, including flags and FP/SIMD state.
// Align the save area explicitly: a descriptor call need not arrive with C call alignment.
.global __desktop_tlsdesc_dynamic
.type __desktop_tlsdesc_dynamic,@function
__desktop_tlsdesc_dynamic:
    .cfi_startproc
    pushfq
    .cfi_def_cfa_offset 16
    push rcx
    .cfi_def_cfa_offset 24
    push rdx
    .cfi_def_cfa_offset 32
    mov rdx, [rax + 8]
    mov rcx, [rdx]
    cmp rcx, qword ptr fs:DESKTOP_TLS_VECTOR_SIZE
    jae .Ltls_slow
    mov rax, qword ptr fs:DESKTOP_TLS_VECTOR
    mov rax, [rax + rcx * 8]
    test rax, rax
    jz .Ltls_slow
    add rax, [rdx + 8]
    sub rax, qword ptr fs:0
    pop rdx
    .cfi_def_cfa_offset 24
    pop rcx
    .cfi_def_cfa_offset 16
    popfq
    .cfi_def_cfa_offset 8
    ret
.Ltls_slow:
    .cfi_def_cfa_offset 32
    mov rax, rdx
    pop rdx
    .cfi_def_cfa_offset 24
    pop rcx
    .cfi_def_cfa_offset 16
    popfq
    .cfi_def_cfa_offset 8
    push rbp
    .cfi_def_cfa_offset 16
    .cfi_offset rbp, -16
    mov rbp, rsp
    .cfi_def_cfa_register rbp
    pushfq
    push rcx
    push rdx
    push rsi
    push rdi
    push r8
    push r9
    push r10
    push r11
    and rsp, -16
    sub rsp, 1024
    fxsave64 [rsp]
    vmovdqu [rsp + 512], ymm0
    vmovdqu [rsp + 544], ymm1
    vmovdqu [rsp + 576], ymm2
    vmovdqu [rsp + 608], ymm3
    vmovdqu [rsp + 640], ymm4
    vmovdqu [rsp + 672], ymm5
    vmovdqu [rsp + 704], ymm6
    vmovdqu [rsp + 736], ymm7
    vmovdqu [rsp + 768], ymm8
    vmovdqu [rsp + 800], ymm9
    vmovdqu [rsp + 832], ymm10
    vmovdqu [rsp + 864], ymm11
    vmovdqu [rsp + 896], ymm12
    vmovdqu [rsp + 928], ymm13
    vmovdqu [rsp + 960], ymm14
    vmovdqu [rsp + 992], ymm15
    vzeroupper
    mov rdi, [rax]
    mov rsi, [rax + 8]
    call __desktop_tlsAddress
    sub rax, qword ptr fs:0
    fxrstor64 [rsp]
    vmovdqu ymm0, [rsp + 512]
    vmovdqu ymm1, [rsp + 544]
    vmovdqu ymm2, [rsp + 576]
    vmovdqu ymm3, [rsp + 608]
    vmovdqu ymm4, [rsp + 640]
    vmovdqu ymm5, [rsp + 672]
    vmovdqu ymm6, [rsp + 704]
    vmovdqu ymm7, [rsp + 736]
    vmovdqu ymm8, [rsp + 768]
    vmovdqu ymm9, [rsp + 800]
    vmovdqu ymm10, [rsp + 832]
    vmovdqu ymm11, [rsp + 864]
    vmovdqu ymm12, [rsp + 896]
    vmovdqu ymm13, [rsp + 928]
    vmovdqu ymm14, [rsp + 960]
    vmovdqu ymm15, [rsp + 992]
    lea rsp, [rbp - 72]
    pop r11
    pop r10
    pop r9
    pop r8
    pop rdi
    pop rsi
    pop rdx
    pop rcx
    popfq
    pop rbp
    .cfi_def_cfa rsp, 8
    ret
    .cfi_endproc
.size __desktop_tlsdesc_dynamic, . - __desktop_tlsdesc_dynamic

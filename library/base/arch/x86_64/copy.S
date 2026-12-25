/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A copy that recovers from a page its pager fails
 *   Desktop Base Library
 **********************************************************/
.intel_syntax noprefix

# An object without .note.GNU-stack is assumed to need an executable stack, and one such object makes
# the whole image's stack executable. The compiler emits the note for C++ translation units; assembly
# must declare it explicitly.
.section .note.GNU-stack,"",@progbits

.text

# Copies rdx bytes from rsi to rdi, which do not overlap, as memcpy does (memcpy.cpp): small copies
# with overlapping loads and stores, and larger ones a cache line of the destination at a time, past
# the cache if ecx is set. Returns zeroes in rax and rdx, a CopyFault (mapped.cpp) of no fault.
#
# Written by hand because the kernel resumes a thread at __desktop_copyRecovery from any load or
# store here (exceptionSetRecovery in exception.h), leaving every register but rax and rdx as it was.
# So nothing here may touch the stack or a register the caller expects back.
.global __desktop_copyRecoverable
.hidden __desktop_copyRecoverable
.type __desktop_copyRecoverable,@function
.balign 64
__desktop_copyRecoverable:
    .cfi_startproc
    cmp rdx, 32
    jb .Lsmall
    cmp rdx, 128
    ja .Llines

    # 32 to 128 bytes: the first and last 32, and with more than 64, the 32 inside each.
    vmovdqu ymm0, [rsi]
    vmovdqu ymm1, [rsi + rdx - 32]
    cmp rdx, 64
    jbe .Ltwo
    vmovdqu ymm2, [rsi + 32]
    vmovdqu ymm3, [rsi + rdx - 64]
    vmovdqu [rdi + 32], ymm2
    vmovdqu [rdi + rdx - 64], ymm3
.Ltwo:
    vmovdqu [rdi], ymm0
    vmovdqu [rdi + rdx - 32], ymm1
    vzeroupper
    xor eax, eax
    xor edx, edx
    ret

    # The first 64 bytes as they lie, then whole lines of the destination from the first that starts
    # after its beginning (r8), and the last 64 bytes as they lie. r9 is where the last 64 start.
.Llines:
    vmovdqu ymm0, [rsi]
    vmovdqu ymm1, [rsi + 32]
    vmovdqu [rdi], ymm0
    vmovdqu [rdi + 32], ymm1
    mov r8, rdi
    and r8, 63
    neg r8
    add r8, 64
    lea r9, [rdx - 64]
    test ecx, ecx
    jnz .Lstreamed

    .balign 32
.Lcached:
    vmovdqu ymm0, [rsi + r8]
    vmovdqu ymm1, [rsi + r8 + 32]
    vmovdqa [rdi + r8], ymm0
    vmovdqa [rdi + r8 + 32], ymm1
    add r8, 64
    cmp r8, r9
    jbe .Lcached
    jmp .Ltail

    .balign 32
.Lstreamed:
    vmovdqu ymm0, [rsi + r8]
    vmovdqu ymm1, [rsi + r8 + 32]
    vmovntdq [rdi + r8], ymm0
    vmovntdq [rdi + r8 + 32], ymm1
    add r8, 64
    cmp r8, r9
    jbe .Lstreamed

    # Non-temporal stores are not ordered with the stores after them, which may tell another thread
    # that the copy is there.
    sfence

.Ltail:
    vmovdqu ymm0, [rsi + r9]
    vmovdqu ymm1, [rsi + r9 + 32]
    vmovdqu [rdi + r9], ymm0
    vmovdqu [rdi + r9 + 32], ymm1
    vzeroupper
    xor eax, eax
    xor edx, edx
    ret

    # Under 32 bytes: the first and last of the largest size that fits, which overlap.
.Lsmall:
    cmp edx, 16
    jb .Lunder16
    vmovdqu xmm0, [rsi]
    vmovdqu xmm1, [rsi + rdx - 16]
    vmovdqu [rdi], xmm0
    vmovdqu [rdi + rdx - 16], xmm1
    xor eax, eax
    xor edx, edx
    ret
.Lunder16:
    cmp edx, 8
    jb .Lunder8
    mov rax, [rsi]
    mov rcx, [rsi + rdx - 8]
    mov [rdi], rax
    mov [rdi + rdx - 8], rcx
    xor eax, eax
    xor edx, edx
    ret
.Lunder8:
    cmp edx, 4
    jb .Lunder4
    mov eax, [rsi]
    mov ecx, [rsi + rdx - 4]
    mov [rdi], eax
    mov [rdi + rdx - 4], ecx
    xor eax, eax
    xor edx, edx
    ret
.Lunder4:
    test edx, edx
    jz .Lnone
    movzx eax, byte ptr [rsi]
    movzx ecx, byte ptr [rsi + rdx - 1]
    cmp edx, 3
    jb .Lends
    movzx r8d, byte ptr [rsi + 1]
    mov [rdi + 1], r8b
.Lends:
    mov [rdi], al
    mov [rdi + rdx - 1], cl
.Lnone:
    xor eax, eax
    xor edx, edx
    ret
.size __desktop_copyRecoverable, . - __desktop_copyRecoverable

# Where the kernel resumes a copy one of whose pages could not be had, with the reason in rax and
# the address in rdx, which are returned to its caller as they are. The fence is for a copy past the
# cache, whose stores so far are not ordered.
.global __desktop_copyRecovery
.hidden __desktop_copyRecovery
.type __desktop_copyRecovery,@function
__desktop_copyRecovery:
    sfence
    vzeroupper
    ret
    .cfi_endproc
.size __desktop_copyRecovery, . - __desktop_copyRecovery

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The switch between host and guest on AMD processors
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/asmoffsets.h>

.intel_syntax noprefix
.text
.code64

# void svmSwitch(SvmSwitch *context)
#
# Called with interrupts off. VMRUN exchanges the registers a processor needs to fetch and to take
# an interrupt, with rax, rsp and rflags; VMLOAD and VMSAVE move the hidden parts of fs, gs, tr and
# ldtr and the system call registers; and the rest is moved here.
#
# From clgi to stgi the host takes nothing, NMIs included, since its registers are only partly its
# own. The interrupt flag is set meanwhile because it is the host's that says whether an interrupt
# ends the guest's turn.
.global _ZN7desktop6kernel9svmSwitchEPNS0_9SvmSwitchE
_ZN7desktop6kernel9svmSwitchEPNS0_9SvmSwitchE:
    push rbp
    push rbx
    push r12
    push r13
    push r14
    push r15
    push rdi

    # Saved each time, since the fs base and the gs base of ring three are the thread's.
    mov rax, qword ptr [rdi+SwHost]
    vmsave rax
    clgi
    sti

    # Loaded under the kernel's xcr0, since an image names components the guest may have off.
    mov rbx, qword ptr [rdi+SwVectors]
    mov eax, 7
    xor edx, edx
    xrstor64 [rbx]
    mov rax, qword ptr [rdi+SwXcr0]
    cmp rax, 7
    je .LguestXcr0
    xor ecx, ecx
    xsetbv
.LguestXcr0:

    mov rax, qword ptr [rdi+SwGuest]
    vmload rax
    mov rbx, qword ptr [rdi+SwRbx]
    mov rcx, qword ptr [rdi+SwRcx]
    mov rdx, qword ptr [rdi+SwRdx]
    mov rsi, qword ptr [rdi+SwRsi]
    mov rbp, qword ptr [rdi+SwRbp]
    mov r8, qword ptr [rdi+SwR8]
    mov r9, qword ptr [rdi+SwR9]
    mov r10, qword ptr [rdi+SwR10]
    mov r11, qword ptr [rdi+SwR11]
    mov r12, qword ptr [rdi+SwR12]
    mov r13, qword ptr [rdi+SwR13]
    mov r14, qword ptr [rdi+SwR14]
    mov r15, qword ptr [rdi+SwR15]
    mov rdi, qword ptr [rdi+SwRdi]

    vmrun rax

    # rax is the guest's control block again and rsp the host's stack; everything else is the
    # guest's. No gs until the second vmload.
    push rdi
    mov rdi, qword ptr [rsp+8]
    mov qword ptr [rdi+SwRbx], rbx
    mov qword ptr [rdi+SwRcx], rcx
    mov qword ptr [rdi+SwRdx], rdx
    mov qword ptr [rdi+SwRsi], rsi
    mov qword ptr [rdi+SwRbp], rbp
    mov qword ptr [rdi+SwR8], r8
    mov qword ptr [rdi+SwR9], r9
    mov qword ptr [rdi+SwR10], r10
    mov qword ptr [rdi+SwR11], r11
    mov qword ptr [rdi+SwR12], r12
    mov qword ptr [rdi+SwR13], r13
    mov qword ptr [rdi+SwR14], r14
    mov qword ptr [rdi+SwR15], r15
    pop qword ptr [rdi+SwRdi]
    vmsave rax
    mov rax, qword ptr [rdi+SwHost]
    vmload rax

    mov eax, 7
    xor edx, edx
    cmp qword ptr [rdi+SwXcr0], rax
    je .LhostXcr0
    xor ecx, ecx
    xsetbv
.LhostXcr0:
    mov rbx, qword ptr [rdi+SwVectors]
    xsave64 [rbx]

    # The control registers compiled code runs with.
    vzeroupper
    fninit
    push InitialMxcsr
    ldmxcsr dword ptr [rsp]
    pop rax

    cli
    stgi

    pop rdi
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbx
    pop rbp
    ret

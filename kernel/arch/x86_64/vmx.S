/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The switch between host and guest on Intel processors
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/asmoffsets.h>

.intel_syntax noprefix
.text
.code64

# bool vmxSwitch(VmxSwitch *context)
#
# Called with interrupts off and the guest's control structure loaded. Entry loads the guest's
# control registers, segments, rsp, rip, rflags and the registers the control structure lists, and
# exit the host's; the general registers, cr2 and the vector registers are moved here, with ds and
# es, which exit leaves null.
#
# Returns true once the guest has run, and false if the processor refused to enter it
# (VMfailInvalid or VMfailValid), with the host's registers but for the general ones. A guest that
# runs stops at vmxExit, on the stack this left.
.global _ZN7desktop6kernel9vmxSwitchEPNS0_9VmxSwitchE
_ZN7desktop6kernel9vmxSwitchEPNS0_9VmxSwitchE:
    push rbp
    push rbx
    push r12
    push r13
    push r14
    push r15
    push rdi
    mov eax, ds
    push rax
    mov eax, es
    push rax

    mov eax, VmxHostRsp
    vmwrite rax, rsp

    # Loaded under the kernel's xcr0, since an image names components the guest may have off.
    mov rbx, qword ptr [rdi+VxVectors]
    mov eax, 7
    xor edx, edx
    xrstor64 [rbx]
    mov rax, qword ptr [rdi+VxXcr0]
    cmp rax, 7
    je .LguestXcr0
    xor ecx, ecx
    xsetbv
.LguestXcr0:

    mov rax, qword ptr [rdi+VxCr2]
    mov cr2, rax

    # Which instruction enters, in flags nothing below changes.
    cmp qword ptr [rdi+VxLaunched], 0
    mov rax, qword ptr [rdi+VxRax]
    mov rbx, qword ptr [rdi+VxRbx]
    mov rcx, qword ptr [rdi+VxRcx]
    mov rdx, qword ptr [rdi+VxRdx]
    mov rsi, qword ptr [rdi+VxRsi]
    mov rbp, qword ptr [rdi+VxRbp]
    mov r8, qword ptr [rdi+VxR8]
    mov r9, qword ptr [rdi+VxR9]
    mov r10, qword ptr [rdi+VxR10]
    mov r11, qword ptr [rdi+VxR11]
    mov r12, qword ptr [rdi+VxR12]
    mov r13, qword ptr [rdi+VxR13]
    mov r14, qword ptr [rdi+VxR14]
    mov r15, qword ptr [rdi+VxR15]
    mov rdi, qword ptr [rdi+VxRdi]
    je .Llaunch
    vmresume
    jmp .Lrefused
.Llaunch:
    vmlaunch
.Lrefused:
    push 0
    jmp .Lsave

# Where every exit lands, with rsp as vmxSwitch wrote it. Everything else but the control registers,
# segments and flags is the guest's.
.global _ZN7desktop6kernel7vmxExitEv
_ZN7desktop6kernel7vmxExitEv:
    push 1
.Lsave:
    # Above: whether the guest ran, es, ds and the context.
    push rdi
    mov rdi, qword ptr [rsp+32]
    mov qword ptr [rdi+VxRax], rax
    mov qword ptr [rdi+VxRbx], rbx
    mov qword ptr [rdi+VxRcx], rcx
    mov qword ptr [rdi+VxRdx], rdx
    mov qword ptr [rdi+VxRsi], rsi
    mov qword ptr [rdi+VxRbp], rbp
    mov qword ptr [rdi+VxR8], r8
    mov qword ptr [rdi+VxR9], r9
    mov qword ptr [rdi+VxR10], r10
    mov qword ptr [rdi+VxR11], r11
    mov qword ptr [rdi+VxR12], r12
    mov qword ptr [rdi+VxR13], r13
    mov qword ptr [rdi+VxR14], r14
    mov qword ptr [rdi+VxR15], r15
    pop qword ptr [rdi+VxRdi]
    mov rax, cr2
    mov qword ptr [rdi+VxCr2], rax

    mov eax, 7
    xor edx, edx
    cmp qword ptr [rdi+VxXcr0], rax
    je .LhostXcr0
    xor ecx, ecx
    xsetbv
.LhostXcr0:
    mov rbx, qword ptr [rdi+VxVectors]
    xsave64 [rbx]

    # The control registers compiled code runs with.
    vzeroupper
    fninit
    push InitialMxcsr
    ldmxcsr dword ptr [rsp]
    pop rax

    pop rax
    pop rcx
    mov es, cx
    pop rcx
    mov ds, cx
    pop rdi
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbx
    pop rbp
    ret

# void vmxTakeInterrupt(InterruptHandler handler)
#
# Runs an interrupt's entry point as the processor would have, with interrupts off, for an interrupt
# the exit has taken from the controller already. Returns with interrupts on, and perhaps much later
# and on another processor, as from any interrupt.
.global _ZN7desktop6kernel16vmxTakeInterruptEPFvvE
_ZN7desktop6kernel16vmxTakeInterruptEPFvvE:
    # The frame the processor pushes, on a stack it aligns first. The call pushes the last of it,
    # where the handler returns to.
    mov rax, rsp
    and rsp, -16
    mov ecx, ss
    push rcx
    push rax
    pushfq
    or qword ptr [rsp], 0x200
    mov ecx, cs
    push rcx
    call rdi
    ret

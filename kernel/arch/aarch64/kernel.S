/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Thread entry and context switch
 *   Desktop Kernel Core Component
 **********************************************************/

#include <arch/asmoffsets.h>

.extern _ZN7desktop6kernel6Thread12selectThreadEv
.extern _ZN7desktop6kernel6Thread14completeSwitchEv
.extern _ZN7desktop6kernel6Thread13terminateSelfEv

.text

// Where a kernel thread starts. Reached by returning from an exception into a trap frame
// Thread::prepareKernelStack built, so a new thread enters the same way threads resume anywhere.
.balign 4
.global _ZN7desktop6kernel17kernelThreadStartEv
.type _ZN7desktop6kernel17kernelThreadStartEv,@function
_ZN7desktop6kernel17kernelThreadStartEv:
.cfi_startproc
.cfi_undefined x30
    mrs x19, sp_el0

    ldr x0, [x19, #ThContext]
    ldr x1, [x19, #ThFunction]
    blr x1

    str x0, [x19, #ThReturnCode]

    mov x0, x19
    bl _ZN7desktop6kernel6Thread13terminateSelfEv

    // terminateSelf does not return.
    brk #0
.cfi_endproc

// The context switch, at the tail of the interrupt path in vectors.S. Entered with a complete trap
// frame on the outgoing thread's kernel stack and nothing of the kernel above it, which is why it
// is here rather than somewhere a C++ function could call it.
//
// The frame holds x0 through x30, so the outgoing thread's whole state is already on its stack, and
// switching threads is just switching stacks.
.balign 4
.global switchThread
.type switchThread,@function
switchThread:
.cfi_startproc
.cfi_def_cfa sp, 0
    // Save the return address, which must survive two calls.
    stp x29, x30, [sp, #-16]!
.cfi_def_cfa_offset 16

    mrs x0, tpidr_el1
    ldr x1, [x0, #PcbCurrentThread]

    // Null until the first switch: boot arrives on the initial stack with nothing to save.
    cbz x1, 1f

    // The resume point is the current stack pointer, below the trap frame and the two words pushed
    // above, which this thread pops when chosen again.
    mov x2, sp
    str x2, [x1, #ThKernelStackPointer]

1:
    bl _ZN7desktop6kernel6Thread12selectThreadEv

    mrs x0, tpidr_el1
    ldr x1, [x0, #PcbCurrentThread]
    ldr x2, [x1, #ThKernelStackPointer]
    mov sp, x2

    // Set SP_EL0 to the running thread. The trap return further up the incoming stack loads the
    // same value from its frame; this makes it correct for the code in between, including
    // completeSwitch.
    msr sp_el0, x1

    // The stack has been switched, so the outgoing thread's stack is no longer in use. Only now may
    // it be handed to anything that uses its kernel stack: a run queue, or the reaper.
    bl _ZN7desktop6kernel6Thread14completeSwitchEv

    ldp x29, x30, [sp], #16
.cfi_def_cfa_offset 0
    ret
.cfi_endproc

// Waits for an interrupt with this processor's power off: void waitWithoutPower(). Called with
// interrupts masked. An Apple processor keeps its system registers and its stack pointer. It loses
// its general registers, and nothing says it keeps the floating point ones, so what the caller is
// owed of both is on the stack meanwhile.
//
// The register is CYC_OVRD, whose bits 25:24 say what WFI does: two leaves the power on, and three
// lets it go. It is put back after, for the other waits.
.balign 4
.global waitWithoutPower
.type waitWithoutPower,@function
waitWithoutPower:
.cfi_startproc
    stp x29, x30, [sp, #-176]!
.cfi_def_cfa_offset 176
.cfi_offset x29, -176
.cfi_offset x30, -168
    stp x18, x19, [sp, #16]
    stp x20, x21, [sp, #32]
    stp x22, x23, [sp, #48]
    stp x24, x25, [sp, #64]
    stp x26, x27, [sp, #80]
    str x28, [sp, #96]
    stp d8, d9, [sp, #112]
    stp d10, d11, [sp, #128]
    stp d12, d13, [sp, #144]
    stp d14, d15, [sp, #160]

    mrs x0, s3_5_c15_c5_0
    orr x0, x0, #(3 << 24)
    msr s3_5_c15_c5_0, x0
    isb
    dsb sy
    wfi

    mrs x0, s3_5_c15_c5_0
    bic x0, x0, #(1 << 24)
    msr s3_5_c15_c5_0, x0
    isb

    ldp x18, x19, [sp, #16]
    ldp x20, x21, [sp, #32]
    ldp x22, x23, [sp, #48]
    ldp x24, x25, [sp, #64]
    ldp x26, x27, [sp, #80]
    ldr x28, [sp, #96]
    ldp d8, d9, [sp, #112]
    ldp d10, d11, [sp, #128]
    ldp d12, d13, [sp, #144]
    ldp d14, d15, [sp, #160]
    ldp x29, x30, [sp], #176
.cfi_def_cfa_offset 0
.cfi_restore x29
.cfi_restore x30
    ret
.cfi_endproc

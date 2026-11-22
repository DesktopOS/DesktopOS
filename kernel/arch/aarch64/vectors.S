/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Exception vectors
 *   Desktop Kernel Core Component
 **********************************************************/

#include <arch/asmoffsets.h>

// VBAR_EL1 has sixteen 128-byte entries, grouped by origin:
//   0x000 current EL, SP_EL0
//   0x200 current EL, SP_ELx
//   0x400 lower EL, AArch64
//   0x600 lower EL, AArch32
// Each group contains synchronous, IRQ, FIQ and SError vectors. The kernel uses
// EL1h and supports no AArch32 processes. Entries record the vector number and
// branch to the common trap-frame path.

// vectorIndex is carried between expansions rather than passed as an argument, because a computed
// macro argument needs .altmacro and its % operator, which changes how every other macro in the
// file is parsed.
.macro VECTOR
.balign 0x80
    sub sp, sp, #SizeofTr
    stp x0, x1, [sp, #(TrX + 0)]
    mov x0, #vectorIndex
    b exceptionEntry
.set vectorIndex, vectorIndex + 1
.endm

.text
.balign 2048
.global exceptionVectors
exceptionVectors:
.set vectorIndex, 0
.rept 16
    VECTOR
.endr

// The common entry. x0 holds the vector index, x0 and x1 are already saved, and sp points at a trap
// frame that is otherwise unfilled.
//
// Every register is saved, not just the caller-saved ones: an exception is not a function call, so
// nothing has spilled x19-x28, and debuggers and panics read the interrupted state from the frame.
.balign 4
.type exceptionEntry, @function
exceptionEntry:
.cfi_startproc simple
.cfi_signal_frame
.cfi_def_cfa sp, SizeofTr
.cfi_rel_offset lr, (TrX + 8 * 30)
    stp x2, x3, [sp, #(TrX + 8 * 2)]
    stp x4, x5, [sp, #(TrX + 8 * 4)]
    stp x6, x7, [sp, #(TrX + 8 * 6)]
    stp x8, x9, [sp, #(TrX + 8 * 8)]
    stp x10, x11, [sp, #(TrX + 8 * 10)]
    stp x12, x13, [sp, #(TrX + 8 * 12)]
    stp x14, x15, [sp, #(TrX + 8 * 14)]
    stp x16, x17, [sp, #(TrX + 8 * 16)]
    stp x18, x19, [sp, #(TrX + 8 * 18)]
    stp x20, x21, [sp, #(TrX + 8 * 20)]
    stp x22, x23, [sp, #(TrX + 8 * 22)]
    stp x24, x25, [sp, #(TrX + 8 * 24)]
    stp x26, x27, [sp, #(TrX + 8 * 26)]
    stp x28, x29, [sp, #(TrX + 8 * 28)]
    str x30, [sp, #(TrX + 8 * 30)]

    // The whole FP/SIMD register file plus FPCR and FPSR. FPCR holds the rounding mode and
    // exception masks, which nothing else restores, so without this one thread's rounding mode
    // would apply to every other thread and the kernel. The frame's 16-byte alignment exists for
    // these stores.
    //
    // Saved on every exception, not just from user mode, because the kernel uses these registers
    // too: the flags that would prevent that also apply to llvm-libc, whose math needs them.
    stp q0, q1, [sp, #(TrQ + 16 * 0)]
    stp q2, q3, [sp, #(TrQ + 16 * 2)]
    stp q4, q5, [sp, #(TrQ + 16 * 4)]
    stp q6, q7, [sp, #(TrQ + 16 * 6)]
    stp q8, q9, [sp, #(TrQ + 16 * 8)]
    stp q10, q11, [sp, #(TrQ + 16 * 10)]
    stp q12, q13, [sp, #(TrQ + 16 * 12)]
    stp q14, q15, [sp, #(TrQ + 16 * 14)]
    stp q16, q17, [sp, #(TrQ + 16 * 16)]
    stp q18, q19, [sp, #(TrQ + 16 * 18)]
    stp q20, q21, [sp, #(TrQ + 16 * 20)]
    stp q22, q23, [sp, #(TrQ + 16 * 22)]
    stp q24, q25, [sp, #(TrQ + 16 * 24)]
    stp q26, q27, [sp, #(TrQ + 16 * 26)]
    stp q28, q29, [sp, #(TrQ + 16 * 28)]
    stp q30, q31, [sp, #(TrQ + 16 * 30)]
    mrs x1, fpsr
    str w1, [sp, #TrFpsr]
    mrs x1, fpcr
    str w1, [sp, #TrFpcr]

    // The syndrome, fault address and return state. SP_EL0 rather than the current stack pointer:
    // this frame is on SP_EL1, and the interrupted code was using SP_EL0.
    mrs x1, esr_el1
    str x1, [sp, #TrErrorCode]
    mrs x1, far_el1
    str x1, [sp, #TrFaultAddress]
    mrs x1, elr_el1
    str x1, [sp, #TrElr]
.cfi_rel_offset pc, TrElr
    mrs x1, spsr_el1
    str x1, [sp, #TrSpsr]
    mrs x1, sp_el0
    str x1, [sp, #TrSp]

    // Load SP_EL0 with the running thread, so currentThread() is a single instruction. It must be
    // one instruction: a thread preempted between reading the per-processor block and loading
    // through it would finish the load against the old processor's block.
    //
    // Reading the pair is safe here because taking an exception masks interrupts, so the thread
    // cannot move between the two instructions. From EL1 this rewrites the same value; from EL0 it
    // replaces the user stack pointer, which the frame now holds.
    mrs x1, tpidr_el1
    ldr x1, [x1, #PcbCurrentThread]
    msr sp_el0, x1

    // Record where a thread entering from EL0 left its state, for the thread state calls. There is
    // a thread whenever EL0 was running.
    ldr x2, [sp, #TrSpsr]
    tst x2, #0xf
    b.ne 1f
    mov x2, sp
    str x2, [x1, #ThUserFrame]
1:

    // The interrupt protection level travels with the frame, since a context switch happens inside
    // an interrupt and returns on a different thread's stack. It is the control block's, which the
    // priority mask follows only from kDevice up (kernel/interrupt-levels.md).
    mrs x1, tpidr_el1
    ldrb w1, [x1, #PcbIrql]
    str x1, [sp, #TrPreviousIrql]

    mov x1, sp
    bl _ZN7desktop6kernel17exceptionDispatchEmPNS0_9TrapFrameE

    // Dispatch returns for anything the interrupted code can continue from, and does not return
    // otherwise.
    //
    // The scheduler interrupt is the exception: switching threads means returning on a different
    // stack, which cannot be expressed in C++. Dispatch sets a flag, and the switch happens here,
    // where the frame is complete and nothing of the kernel remains above it.
    cbz x0, exceptionReturn
    bl switchThread

.global exceptionReturn
.type exceptionReturn, @function
exceptionReturn:
    // A synchronous exception enabled IRQs while its handler ran. Mask them again before restoring
    // ELR_EL1 and SPSR_EL1: they form one return state, and an interrupt taken between the two
    // writes replaces both with its own. Returning from that interrupt would leave this path mixing
    // its ELR with our SPSR (or vice versa) at the final eret; a scheduler interrupt there can even
    // return to this routine in user mode.
    //
    // IRQ exceptions already have PSTATE.I set, so this is harmless there. The final eret restores
    // the interrupted PSTATE, including its mask, atomically with ELR.
    msr daifset, #2

    // Put back the level the frame saved, and the mask with it where the mask the two levels need
    // differs: priorityForIrql's (15 - level) << 4 from kDevice (3) up, and kNormal's 0xf0 below.
    // Below kDispatch, this processor sends itself the dispatch-level interrupts held meanwhile,
    // which arrive once eret unmasks IRQs.
    ldr x1, [sp, #TrPreviousIrql]
    mrs x2, tpidr_el1
    ldrb w3, [x2, #PcbIrql]
    strb w1, [x2, #PcbIrql]
    mov w4, #0xf0
    cmp w1, #3
    b.lo 6f
    mov w4, #0xf
    sub w4, w4, w1
    lsl w4, w4, #4
6:
    mov w5, #0xf0
    cmp w3, #3
    b.lo 7f
    mov w5, #0xf
    sub w5, w5, w3
    lsl w5, w5, #4
7:
    cmp w4, w5
    b.eq 8f
    msr s3_0_c4_c6_0, x4
8:
    cmp w1, #2
    b.hs 9f
    ldrb w3, [x2, #PcbDeferredDispatch]
    cbz w3, 9f
    bl _ZN7desktop6kernel23deliverDeferredDispatchEv
9:

    // A thread asked to terminate dies here, on its way back to EL0. Every exception leaves through
    // this path, and it is the one point where the thread is at passive level with nothing of the
    // kernel left on its stack to unwind.
    //
    // Only frames returning to EL0 are checked. Kernel threads never return through one, and SP_EL0
    // is zero until there is a thread, which amounts to the same test. The registers read here are
    // reloaded from the frame below, so nothing needs preserving across the call.
    // terminateCurrentThread does not return and ends waiting for the scheduler, which is why
    // interrupts are unmasked first.
    //
    // A thread suspended or held stops here too, for the same reason, and then starts this path
    // again: it may have been asked to terminate while it waited. See kernel/exceptions.md.
    ldr x1, [sp, #TrSpsr]
    tst x1, #0xf
    b.ne 1f
    mrs x0, sp_el0
    cbz x0, 1f
    ldrb w1, [x0, #ThTerminate]
    cbz w1, 3f
    msr daifclr, #2
    bl _ZN7desktop6kernel22terminateCurrentThreadEv
3:
    ldrb w1, [x0, #ThStop]
    cbz w1, 4f
    msr daifclr, #2
    mov x0, sp
    bl _ZN7desktop6kernel6Thread12stopAtReturnEPNS0_9TrapFrameE
    b exceptionReturn
4:
    // Software step. MDSCR_EL1.SS arms it for whatever EL0 runs next, so it follows the thread
    // being returned to, and SPSR_EL1.SS lets that thread run one instruction before the step
    // exception. MDSCR_EL1 is written only when it changes.
    ldrb w1, [x0, #ThSingleStep]
    mrs x2, mdscr_el1
    and x3, x2, #1
    cmp x3, x1
    b.eq 5f
    bfi x2, x1, #0, #1
    msr mdscr_el1, x2
5:
    cbz w1, 1f
    ldr x2, [sp, #TrSpsr]
    orr x2, x2, #(1 << 21)
    str x2, [sp, #TrSpsr]
1:

    ldr x1, [sp, #TrElr]
    msr elr_el1, x1
    ldr x1, [sp, #TrSpsr]
    msr spsr_el1, x1
    ldr x1, [sp, #TrSp]
    msr sp_el0, x1

    ldr w1, [sp, #TrFpsr]
    msr fpsr, x1
    ldr w1, [sp, #TrFpcr]
    msr fpcr, x1
    ldp q0, q1, [sp, #(TrQ + 16 * 0)]
    ldp q2, q3, [sp, #(TrQ + 16 * 2)]
    ldp q4, q5, [sp, #(TrQ + 16 * 4)]
    ldp q6, q7, [sp, #(TrQ + 16 * 6)]
    ldp q8, q9, [sp, #(TrQ + 16 * 8)]
    ldp q10, q11, [sp, #(TrQ + 16 * 10)]
    ldp q12, q13, [sp, #(TrQ + 16 * 12)]
    ldp q14, q15, [sp, #(TrQ + 16 * 14)]
    ldp q16, q17, [sp, #(TrQ + 16 * 16)]
    ldp q18, q19, [sp, #(TrQ + 16 * 18)]
    ldp q20, q21, [sp, #(TrQ + 16 * 20)]
    ldp q22, q23, [sp, #(TrQ + 16 * 22)]
    ldp q24, q25, [sp, #(TrQ + 16 * 24)]
    ldp q26, q27, [sp, #(TrQ + 16 * 26)]
    ldp q28, q29, [sp, #(TrQ + 16 * 28)]
    ldp q30, q31, [sp, #(TrQ + 16 * 30)]

    ldp x2, x3, [sp, #(TrX + 8 * 2)]
    ldp x4, x5, [sp, #(TrX + 8 * 4)]
    ldp x6, x7, [sp, #(TrX + 8 * 6)]
    ldp x8, x9, [sp, #(TrX + 8 * 8)]
    ldp x10, x11, [sp, #(TrX + 8 * 10)]
    ldp x12, x13, [sp, #(TrX + 8 * 12)]
    ldp x14, x15, [sp, #(TrX + 8 * 14)]
    ldp x16, x17, [sp, #(TrX + 8 * 16)]
    ldp x18, x19, [sp, #(TrX + 8 * 18)]
    ldp x20, x21, [sp, #(TrX + 8 * 20)]
    ldp x22, x23, [sp, #(TrX + 8 * 22)]
    ldp x24, x25, [sp, #(TrX + 8 * 24)]
    ldp x26, x27, [sp, #(TrX + 8 * 26)]
    ldp x28, x29, [sp, #(TrX + 8 * 28)]
    ldr x30, [sp, #(TrX + 8 * 30)]
    ldp x0, x1, [sp, #(TrX + 0)]

    add sp, sp, #SizeofTr
    eret
.cfi_endproc
.size exceptionEntry, . - exceptionEntry

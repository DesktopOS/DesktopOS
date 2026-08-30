/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Exception vectors
 *   Desktop Kernel Core Component
 **********************************************************/

#include <arch/asmoffsets.h>

// VBAR_EL1 points at a table of sixteen entries, 0x80 bytes apart, selected by where the exception
// came from and what kind it was:
//
//     0x000   current EL, SP_EL0        synchronous, IRQ, FIQ, SError
//     0x200   current EL, SP_ELx        synchronous, IRQ, FIQ, SError
//     0x400   lower EL, AArch64         synchronous, IRQ, FIQ, SError
//     0x600   lower EL, AArch32         synchronous, IRQ, FIQ, SError
//
// The kernel runs at EL1h, which is to say on SP_EL1, so the first four are unreachable and exist
// only to be reported if they ever are reached. The last four are unreachable for a different
// reason: nothing in this system is AArch32.
//
// An entry has 32 instructions to work with, which is not enough to save a trap frame in, so each
// one records which vector it was and branches to the common path below.

// vectorIndex is carried between expansions rather than passed in, because passing a computed
// argument to a macro needs .altmacro and its % operator, which changes how every other macro in
// the file is parsed.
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

// The common entry. x0 holds the vector index, x0 and x1 are already saved, and sp points at a
// trap frame that is otherwise still to be filled in.
//
// Every register is saved, not just the caller-saved ones. An exception is not a function call:
// there is no callee that has already spilled x19-x28 on the interrupted code's behalf, and the
// frame is also what a debugger and a panic read the interrupted state out of.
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

    // The whole floating point and SIMD file, and the two control registers with it. FPCR carries
    // the rounding mode and the exception masks, which are processor state that nothing else puts
    // back -- so without this a thread that sets a rounding mode imposes it on every other thread
    // and on the kernel. This is the store the frame layout is 16-byte aligned for.
    //
    // Saved unconditionally rather than only for traps from user mode, because the kernel itself
    // uses these registers: the flag group that would have kept it from doing so reaches
    // llvm-libc, whose maths cannot be compiled without them.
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

    // What the exception was, what address caused it, and the state to return to. SP_EL0 rather
    // than the current stack pointer: this frame is sitting on SP_EL1, and what the interrupted
    // code was using is the other one.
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

    // SP_EL0 becomes the thread that is running, which is what makes currentThread() a single
    // instruction -- and a single instruction is what it has to be, because a thread preempted
    // between a read of the per-processor block and a load through it finishes the load against the
    // block of the processor it left.
    //
    // Safe to read the pair here, and only here: taking an exception masks interrupts in PSTATE, so
    // nothing can move this thread between the two instructions below. An entry from EL1 is
    // rewriting the register with what it already held; an entry from EL0 is replacing the user
    // stack pointer, which the frame now carries.
    mrs x1, tpidr_el1
    ldr x1, [x1, #PcbCurrentThread]
    msr sp_el0, x1

    // The interrupt protection level, which travels with the frame because a context switch happens
    // inside an interrupt and comes back on a different thread's stack -- so the level to return to
    // cannot be kept anywhere but here.
    mrs x1, s3_0_c4_c6_0
    str x1, [sp, #TrPreviousIrql]

    mov x1, sp
    bl _ZN7desktop6kernel17exceptionDispatchEmPNS0_9TrapFrameE

    // Dispatch returns for anything the interrupted code can carry on from, and does not return at
    // all for anything else.
    //
    // A scheduler interrupt is the one thing it cannot finish for itself: choosing another thread
    // means leaving on a different stack from the one this arrived on, and there is no way to say
    // that in C++. It sets a flag instead, and the switch happens here, where the frame is complete
    // and nothing of the kernel's is above it.
    cbz x0, exceptionReturn
    bl switchThread

.global exceptionReturn
.type exceptionReturn, @function
exceptionReturn:
    // A synchronous exception enabled IRQ delivery while its handler ran. Close it again before
    // restoring ELR_EL1 and SPSR_EL1: they are the two halves of one return state, but an interrupt
    // taken between their writes replaces both with its own state. Returning from that interrupt
    // would then leave this path to combine its ELR with our SPSR (or the reverse) at the final
    // eret. In particular, a scheduler interrupt between the two writes can return to this very
    // routine in user mode.
    //
    // An IRQ exception already has PSTATE.I set, so this is harmless on that path. The final eret
    // restores the interrupted PSTATE, including its interrupt mask, atomically with its ELR.
    msr daifset, #2

    ldr x1, [sp, #TrPreviousIrql]
    msr s3_0_c4_c6_0, x1

    // A thread that has been asked to terminate dies here, on its own way back to ring three. Every
    // exception and interrupt leaves through this path, which makes it the one point where the
    // thread is running its own code at passive level with nothing of the kernel's left on its
    // stack to unwind.
    //
    // Only frames returning to EL0 are asked. A kernel thread never leaves through one, and SP_EL0
    // is zero until there is a thread to hold, which is the same test. The registers this reads are
    // reloaded from the frame below, so there is nothing to preserve across the call --
    // terminateCurrentThread does not return, and it ends in a halt waiting for the scheduler,
    // which is why interrupts are unmasked again first.
    ldr x1, [sp, #TrSpsr]
    tst x1, #0xf
    b.ne 1f
    mrs x0, sp_el0
    cbz x0, 1f
    ldrb w1, [x0, #ThTerminate]
    cbz w1, 1f
    msr daifclr, #2
    bl _ZN7desktop6kernel22terminateCurrentThreadEv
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

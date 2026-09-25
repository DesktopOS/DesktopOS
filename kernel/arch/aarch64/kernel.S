/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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
// Simpler than x86-64, whose trap frame only holds the registers a C++ call would clobber, so a
// switch must save the callee-saved ones into a separate NvContext. Here the frame holds x0 through
// x30, so the outgoing thread's whole state is already on its stack, and switching threads is just
// switching stacks.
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

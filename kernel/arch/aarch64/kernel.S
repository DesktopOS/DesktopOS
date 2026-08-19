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

// Where a kernel thread begins. Reached by returning from an exception into a trap frame that
// Thread::prepareKernelStack built, so the thread arrives here the same way every other thread
// arrives anywhere -- there is no separate path for the first time.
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

// The context switch, tail of the interrupt path in vectors.S. Entered with a complete trap frame
// on the outgoing thread's kernel stack and nothing of the kernel's above it, which is the whole
// reason it lives here rather than anywhere a C++ function could be called from.
//
// Simpler than the x86-64 counterpart, and for one reason: that port's trap frame holds only the
// registers a C++ call would have destroyed, so a switch has to save the callee-saved ones into a
// separate NvContext. Here the frame holds all of x0 to x30, so the outgoing thread's entire state
// is already sitting on its own stack. Switching threads is switching stacks and nothing else.
.balign 4
.global switchThread
.type switchThread,@function
switchThread:
.cfi_startproc
.cfi_def_cfa sp, 0
    // Room for the return address, which has to survive two calls.
    stp x29, x30, [sp, #-16]!
.cfi_def_cfa_offset 16

    mrs x0, tpidr_el1
    ldr x1, [x0, #PcbCurrentThread]

    // Null until the first switch: boot arrives here on the initial stack with nothing to save.
    cbz x1, 1f

    // Where to resume, which is the stack pointer as it stands -- below the trap frame and below
    // the two words pushed above, both of which this thread will pop when it is chosen again.
    mov x2, sp
    str x2, [x1, #ThKernelStackPointer]

1:
    bl _ZN7desktop6kernel6Thread12selectThreadEv

    mrs x0, tpidr_el1
    ldr x1, [x0, #PcbCurrentThread]
    ldr x2, [x1, #ThKernelStackPointer]
    mov sp, x2

    // And the thread that is running, which SP_EL0 holds at EL1. The trap return further up the
    // incoming thread's stack will load the same value out of its frame; this is what makes the
    // register right for the code in between, which includes completeSwitch.
    msr sp_el0, x1

    // The stack has been switched, so the outgoing thread is no longer standing on its own. Only
    // now may it be handed to anyone who will act on its kernel stack -- a run queue it is resumed
    // from, or the reaper that frees it.
    bl _ZN7desktop6kernel6Thread14completeSwitchEv

    ldp x29, x30, [sp], #16
.cfi_def_cfa_offset 0
    ret
.cfi_endproc

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The kernel's part at EL2
 *   Desktop Kernel Core Component
 **********************************************************/

// What runs at EL2 when the kernel was entered there (<arch/hyp.h>, kernel/guests.md#aarch64). The
// kernel itself runs at EL1 and calls in with `hvc #0`, the call's number in x0.
//
// Everything here runs at its physical address: first with EL2's translation off, then with an
// identity map. So it reaches its own code PC-relative and nothing else of the image's: the
// HypProcessor is in TPIDR_EL2, and what a call works on is passed by physical address.

#include <arch/asmoffsets.h>

// ICC_SRE_EL2, which not every assembler names.
#define ICC_SRE_EL2 S3_4_C12_C9_5

// The pointer authentication keys, low half then high: A instruction, B instruction, A data, B data
// and generic.
#define APIAKEYLO_EL1 S3_0_C2_C1_0
#define APIAKEYHI_EL1 S3_0_C2_C1_1
#define APIBKEYLO_EL1 S3_0_C2_C1_2
#define APIBKEYHI_EL1 S3_0_C2_C1_3
#define APDAKEYLO_EL1 S3_0_C2_C2_0
#define APDAKEYHI_EL1 S3_0_C2_C2_1
#define APDBKEYLO_EL1 S3_0_C2_C2_2
#define APDBKEYHI_EL1 S3_0_C2_C2_3
#define APGAKEYLO_EL1 S3_0_C2_C3_0
#define APGAKEYHI_EL1 S3_0_C2_C3_1

// HypCall and HypExit.
.set CALL_INITIALIZE, 0
.set CALL_RUN, 1
.set CALL_INVALIDATE, 2
.set CALL_DESCRIBE, 3
.set CALL_IDENTITY, 4

.set EXIT_SYNCHRONOUS, 0
.set EXIT_INTERRUPT, 1
.set EXIT_FAST_INTERRUPT, 2
.set EXIT_ERROR, 3

// HypGuest::flush.
.set FLUSH_GUEST, 0
.set FLUSH_ALL, 1

// What a call that EL2 could not finish returns in x0 (kHypFailed), with ESR_EL2, ELR_EL2 and
// FAR_EL2 in x1 to x3.
.set FAILED, -2

// HypSystemRegisters, in order, two at a time. \base is the structure's address; x2 and x3 are
// clobbered.
.macro system_registers op, base
    system_pair \op, \base, 0, sctlr_el1, cpacr_el1
    system_pair \op, \base, 16, ttbr0_el1, ttbr1_el1
    system_pair \op, \base, 32, tcr_el1, esr_el1
    system_pair \op, \base, 48, afsr0_el1, afsr1_el1
    system_pair \op, \base, 64, far_el1, mair_el1
    system_pair \op, \base, 80, amair_el1, vbar_el1
    system_pair \op, \base, 96, contextidr_el1, tpidr_el1
    system_pair \op, \base, 112, tpidr_el0, tpidrro_el0
    system_pair \op, \base, 128, par_el1, cntkctl_el1
    system_pair \op, \base, 144, csselr_el1, mdscr_el1
    system_pair \op, \base, 160, sp_el0, sp_el1
    system_pair \op, \base, 176, elr_el1, spsr_el1
.endm

// HypSystemRegisters::keys, if the processor has them: \have is nonzero if it does.
.macro key_registers op, base, have
    cbz \have, 1f
    system_pair \op, \base, SysKeys, APIAKEYLO_EL1, APIAKEYHI_EL1
    system_pair \op, \base, (SysKeys + 16), APIBKEYLO_EL1, APIBKEYHI_EL1
    system_pair \op, \base, (SysKeys + 32), APDAKEYLO_EL1, APDAKEYHI_EL1
    system_pair \op, \base, (SysKeys + 48), APDBKEYLO_EL1, APDBKEYHI_EL1
    system_pair \op, \base, (SysKeys + 64), APGAKEYLO_EL1, APGAKEYHI_EL1
1:
.endm

.macro system_pair op, base, offset, first, second
.ifc \op, save
    mrs x2, \first
    mrs x3, \second
    stp x2, x3, [\base, #\offset]
.else
    ldp x2, x3, [\base, #\offset]
    msr \first, x2
    msr \second, x3
.endif
.endm

// An FpuState at \base. x2 is clobbered.
.macro fpu_registers op, base
.ifc \op, save
    stp q0, q1, [\base, #0]
    stp q2, q3, [\base, #32]
    stp q4, q5, [\base, #64]
    stp q6, q7, [\base, #96]
    stp q8, q9, [\base, #128]
    stp q10, q11, [\base, #160]
    stp q12, q13, [\base, #192]
    stp q14, q15, [\base, #224]
    stp q16, q17, [\base, #256]
    stp q18, q19, [\base, #288]
    stp q20, q21, [\base, #320]
    stp q22, q23, [\base, #352]
    stp q24, q25, [\base, #384]
    stp q26, q27, [\base, #416]
    stp q28, q29, [\base, #448]
    stp q30, q31, [\base, #480]
    mrs x2, fpsr
    str w2, [\base, #FpuFpsr]
    mrs x2, fpcr
    str w2, [\base, #FpuFpcr]
.else
    ldp q0, q1, [\base, #0]
    ldp q2, q3, [\base, #32]
    ldp q4, q5, [\base, #64]
    ldp q6, q7, [\base, #96]
    ldp q8, q9, [\base, #128]
    ldp q10, q11, [\base, #160]
    ldp q12, q13, [\base, #192]
    ldp q14, q15, [\base, #224]
    ldp q16, q17, [\base, #256]
    ldp q18, q19, [\base, #288]
    ldp q20, q21, [\base, #320]
    ldp q22, q23, [\base, #352]
    ldp q24, q25, [\base, #384]
    ldp q26, q27, [\base, #416]
    ldp q28, q29, [\base, #448]
    ldp q30, q31, [\base, #480]
    ldr w2, [\base, #FpuFpsr]
    msr fpsr, x2
    ldr w2, [\base, #FpuFpcr]
    msr fpcr, x2
.endif
.endm

// The list registers, of which the processor has \count (1 to 16), to or from the array at \base.
// Branches into the run of sixteen at the last \count, each two instructions. x4 and x5 are
// clobbered.
.macro list_registers op, base, count
    adr x4, 2f
    sub x4, x4, \count, lsl #3
    br x4
.ifc \op, save
    list_save \base, 15
    list_save \base, 14
    list_save \base, 13
    list_save \base, 12
    list_save \base, 11
    list_save \base, 10
    list_save \base, 9
    list_save \base, 8
    list_save \base, 7
    list_save \base, 6
    list_save \base, 5
    list_save \base, 4
    list_save \base, 3
    list_save \base, 2
    list_save \base, 1
    list_save \base, 0
.else
    list_load \base, 15
    list_load \base, 14
    list_load \base, 13
    list_load \base, 12
    list_load \base, 11
    list_load \base, 10
    list_load \base, 9
    list_load \base, 8
    list_load \base, 7
    list_load \base, 6
    list_load \base, 5
    list_load \base, 4
    list_load \base, 3
    list_load \base, 2
    list_load \base, 1
    list_load \base, 0
.endif
2:
.endm

.macro list_save base, n
    mrs x5, ich_lr\n\()_el2
    str x5, [\base, #(\n * 8)]
.endm

.macro list_load base, n
    ldr x5, [\base, #(\n * 8)]
    msr ich_lr\n\()_el2, x5
.endm

// The active priority registers, of which there are \count of each group (1, 2 or 4), to or from
// HypInterface::activePriorities at \base. x2 is clobbered.
.macro priority_registers op, base, count
    priority_register \op, \base, 0, 0
    priority_register \op, \base, 1, 0
    cmp \count, #2
    b.lo 3f
    priority_register \op, \base, 0, 1
    priority_register \op, \base, 1, 1
    cmp \count, #4
    b.lo 3f
    priority_register \op, \base, 0, 2
    priority_register \op, \base, 1, 2
    priority_register \op, \base, 0, 3
    priority_register \op, \base, 1, 3
3:
.endm

.macro priority_register op, base, group, n
.ifc \op, save
    mrs x2, ich_ap\group\()r\n\()_el2
    str x2, [\base, #((\group * 4 + \n) * 8)]
.else
    ldr x2, [\base, #((\group * 4 + \n) * 8)]
    msr ich_ap\group\()r\n\()_el2, x2
.endif
.endm

.text

// What start.S installs. It takes the kernel's first call: HypCall::kInitialize, which replaces it
// with hypVectors, or HypCall::kIdentity where VHE cannot be turned off. Runs with EL2's translation
// and caches off and no stack.
.balign 2048
.global hypStubVectors
hypStubVectors:
.rept 8
.balign 0x80
    b .
.endr
.balign 0x80
    b stubCall
.rept 7
.balign 0x80
    b .
.endr

stubCall:
    cmp x0, #CALL_IDENTITY
    b.eq stubIdentity
    cbnz x0, stubRefused
    msr ttbr0_el2, x1
    msr tcr_el2, x2
    msr mair_el2, x3
    msr vtcr_el2, x8
    msr hcr_el2, x9
    isb

    // Nothing EL2 cached with its translation off may be used with it on.
    tlbi alle2
    dsb nsh
    ic iallu
    dsb nsh
    isb

    // The map is an identity one, so the next instruction is where it was.
    msr sctlr_el2, x4
    isb

    msr vbar_el2, x5
    msr tpidr_el2, x6
    mov sp, x7
    isb
    mov x0, xzr
    eret

stubIdentity:
    msr vtcr_el2, x1
    msr vttbr_el2, x2
    mrs x3, hcr_el2
    orr x3, x3, #1 // VM
    msr hcr_el2, x3
    isb

    // Nothing cached without stage 2 may be used with it.
    tlbi alle1
    dsb nsh
    isb
    mov x0, xzr
    eret

stubRefused:
    mov x0, #-1
    eret

// The vectors from then on. The current level's mean EL2 itself faulted; a lower level's mean a
// call from the kernel, or the guest stopping.
.balign 2048
.global hypVectors
hypVectors:
.rept 8
.balign 0x80
    b hypFailed
.endr

// Synchronous, from EL1 or EL0 in AArch64: a call if no guest is running, else the guest's exit.
.balign 0x80
    stp x0, x1, [sp, #-16]!
    mrs x0, tpidr_el2
    ldr x1, [x0, #HpGuest]
    cbz x1, hostCall
    mov x0, #EXIT_SYNCHRONOUS
    b guestExit

// Interrupts and system errors from a lower level, which reach EL2 only while a guest runs: the
// host's go to EL1.
.balign 0x80
    stp x0, x1, [sp, #-16]!
    mov x0, #EXIT_INTERRUPT
    b guestExit

.balign 0x80
    stp x0, x1, [sp, #-16]!
    mov x0, #EXIT_FAST_INTERRUPT
    b guestExit

.balign 0x80
    stp x0, x1, [sp, #-16]!
    mov x0, #EXIT_ERROR
    b guestExit

// AArch32, which neither the kernel nor a guest runs.
.rept 4
.balign 0x80
    b hypFailed
.endr

// [sp] holds the kernel's x0 and x1, and x0 is the HypProcessor. x15 to x17 are free: a call
// clobbers what a function call may.
hostCall:
    mov x17, x0
    ldp x0, x1, [sp], #16

    // Where the call came from, for hypFailed to return to.
    mrs x15, elr_el2
    mrs x16, spsr_el2
    stp x15, x16, [x17, #HpElr]

    cmp x0, #CALL_RUN
    b.eq hypRun
    cmp x0, #CALL_INVALIDATE
    b.eq hypInvalidate
    cmp x0, #CALL_DESCRIBE
    b.eq hypDescribe
    mov x0, #-1
    eret

hypDescribe:
    mrs x0, ich_vtr_el2
    mrs x1, mdcr_el2
    mrs x2, hcr_el2
    mrs x3, cnthctl_el2
    eret

// x1 is the VTTBR_EL2 naming the guest, and x2 how many of HypProcessor::pages to invalidate, or zero
// for all of them. A translation the guest's stage 1 made from one of those pages is cached under
// the address the guest used, which is not known here, so every stage 1 translation goes too.
hypInvalidate:
    mrs x3, vttbr_el2
    msr vttbr_el2, x1
    isb
    dsb ishst
    cbz x2, 2f

    add x4, x17, #HpPages
1:
    ldr x5, [x4], #8
    tlbi ipas2e1is, x5
    subs x2, x2, #1
    b.ne 1b
    dsb ish
    tlbi vmalle1is
    b 3f

2:
    tlbi vmalls12e1is

3:
    dsb ish
    isb
    msr vttbr_el2, x3
    isb
    mov x0, xzr
    eret

// x1 is the HypGuest, and x17 the HypProcessor. Saves the kernel, loads the guest and enters it; the
// kernel continues from guestExit.
hypRun:
    stp x18, x19, [x17, #(HpX + 0)]
    stp x20, x21, [x17, #(HpX + 16)]
    stp x22, x23, [x17, #(HpX + 32)]
    stp x24, x25, [x17, #(HpX + 48)]
    stp x26, x27, [x17, #(HpX + 64)]
    stp x28, x29, [x17, #(HpX + 80)]
    str x30, [x17, #(HpX + 96)]
    mov x21, x17
    mov x20, x1

    add x19, x21, #HpSystem
    system_registers save, x19
    ldr x18, [x21, #HpKeys]
    key_registers save, x19, x18
    add x19, x21, #HpFpu
    fpu_registers save, x19

    // The guest's controls. VMPIDR_EL2 and VPIDR_EL2 are what its MPIDR_EL1 and MIDR_EL1 read.
    ldp x2, x3, [x20, #HgHcr]
    msr hcr_el2, x2
    msr vttbr_el2, x3
    ldp x2, x3, [x20, #HgMdcr]
    msr mdcr_el2, x2
    msr cptr_el2, x3
    ldp x2, x3, [x20, #HgCnthctl]
    msr cnthctl_el2, x2
    msr cntvoff_el2, x3
    ldp x2, x3, [x20, #HgAffinity]
    msr vmpidr_el2, x2
    msr vpidr_el2, x3
    isb

    // The TLB maintenance the kernel asked for, under the guest's VMID.
    ldr x2, [x20, #HgFlush]
    tbz x2, #FLUSH_ALL, 1f
    tlbi alle1
    b 2f
1:
    tbz x2, #FLUSH_GUEST, 3f
    tlbi vmalls12e1
2:
    dsb nsh
    isb
3:
    str xzr, [x20, #HgFlush]

    add x19, x20, #HgSystem
    system_registers load, x19
    key_registers load, x19, x18

    ldp x2, x3, [x20, #HgTimerControl]
    msr cntv_cval_el0, x3
    msr cntv_ctl_el0, x2

    // The virtual CPU interface, enabled last.
    ldr x2, [x20, #HgMachine]
    msr ich_vmcr_el2, x2
    add x19, x20, #HgActivePriorities
    ldr x6, [x21, #HpPriorityRegisters]
    priority_registers load, x19, x6
    add x19, x20, #HgLists
    ldr x6, [x21, #HpLists]
    list_registers load, x19, x6
    ldr x2, [x20, #HgControl]
    msr ich_hcr_el2, x2

    add x19, x20, #HgFpu
    fpu_registers load, x19

    ldp x2, x3, [x20, #HgPc]
    msr elr_el2, x2
    msr spsr_el2, x3

    str x20, [x21, #HpGuest]

    mov x0, x20
    ldp x2, x3, [x0, #(HgX + 16)]
    ldp x4, x5, [x0, #(HgX + 32)]
    ldp x6, x7, [x0, #(HgX + 48)]
    ldp x8, x9, [x0, #(HgX + 64)]
    ldp x10, x11, [x0, #(HgX + 80)]
    ldp x12, x13, [x0, #(HgX + 96)]
    ldp x14, x15, [x0, #(HgX + 112)]
    ldp x16, x17, [x0, #(HgX + 128)]
    ldp x18, x19, [x0, #(HgX + 144)]
    ldp x20, x21, [x0, #(HgX + 160)]
    ldp x22, x23, [x0, #(HgX + 176)]
    ldp x24, x25, [x0, #(HgX + 192)]
    ldp x26, x27, [x0, #(HgX + 208)]
    ldp x28, x29, [x0, #(HgX + 224)]
    ldr x30, [x0, #(HgX + 240)]
    ldp x0, x1, [x0, #(HgX + 0)]
    eret

// The guest stopped. [sp] holds its x0 and x1, and x0 is the HypExit. Saves the guest, puts the
// kernel back, and returns from its hypRun call with the HypExit in x0.
guestExit:
    mrs x1, tpidr_el2
    ldr x1, [x1, #HpGuest]
    stp x2, x3, [x1, #(HgX + 16)]
    stp x4, x5, [x1, #(HgX + 32)]
    stp x6, x7, [x1, #(HgX + 48)]
    stp x8, x9, [x1, #(HgX + 64)]
    stp x10, x11, [x1, #(HgX + 80)]
    stp x12, x13, [x1, #(HgX + 96)]
    stp x14, x15, [x1, #(HgX + 112)]
    stp x16, x17, [x1, #(HgX + 128)]
    stp x18, x19, [x1, #(HgX + 144)]
    stp x20, x21, [x1, #(HgX + 160)]
    stp x22, x23, [x1, #(HgX + 176)]
    stp x24, x25, [x1, #(HgX + 192)]
    stp x26, x27, [x1, #(HgX + 208)]
    stp x28, x29, [x1, #(HgX + 224)]
    str x30, [x1, #(HgX + 240)]
    ldp x2, x3, [sp], #16
    stp x2, x3, [x1, #(HgX + 0)]

    mov x22, x0
    mov x20, x1
    mrs x21, tpidr_el2
    ldr x18, [x21, #HpKeys]

    mrs x2, elr_el2
    mrs x3, spsr_el2
    stp x2, x3, [x20, #HgPc]
    mrs x2, esr_el2
    str x2, [x20, #HgSyndrome]
    mrs x2, far_el2
    str x2, [x20, #HgFaultAddress]
    mrs x2, hpfar_el2
    str x2, [x20, #HgFaultPage]

    add x19, x20, #HgSystem
    system_registers save, x19
    key_registers save, x19, x18

    // The virtual timer is the guest's alone: off, its interrupt can only be one the guest's state
    // explains.
    mrs x2, cntv_ctl_el0
    mrs x3, cntv_cval_el0
    stp x2, x3, [x20, #HgTimerControl]
    msr cntv_ctl_el0, xzr

    mrs x2, ich_vmcr_el2
    str x2, [x20, #HgMachine]
    mrs x2, ich_misr_el2
    str x2, [x20, #HgMaintenance]
    mrs x2, ich_elrsr_el2
    str x2, [x20, #HgEmpty]
    mrs x2, ich_eisr_el2
    str x2, [x20, #HgEnded]
    add x19, x20, #HgActivePriorities
    ldr x6, [x21, #HpPriorityRegisters]
    priority_registers save, x19, x6
    add x19, x20, #HgLists
    ldr x6, [x21, #HpLists]
    list_registers save, x19, x6
    msr ich_hcr_el2, xzr

    add x19, x20, #HgFpu
    fpu_registers save, x19

    // The kernel's controls, and VMID 0, which is the kernel's: EL1's translations are tagged with
    // VTTBR_EL2's VMID even with stage 2 off.
    ldr x2, [x21, #HpHcr]
    msr hcr_el2, x2
    msr vttbr_el2, xzr
    ldp x2, x3, [x21, #HpMdcr]
    msr mdcr_el2, x2
    msr cptr_el2, x3
    ldr x2, [x21, #HpCnthctl]
    msr cnthctl_el2, x2
    msr cntvoff_el2, xzr
    ldp x2, x3, [x21, #HpAffinity]
    msr vmpidr_el2, x2
    msr vpidr_el2, x3

    add x19, x21, #HpSystem
    system_registers load, x19
    key_registers load, x19, x18
    add x19, x21, #HpFpu
    fpu_registers load, x19

    str xzr, [x21, #HpGuest]
    ldp x2, x3, [x21, #HpElr]
    msr elr_el2, x2
    msr spsr_el2, x3

    mov x0, x22
    mov x17, x21
    ldp x18, x19, [x17, #(HpX + 0)]
    ldp x20, x21, [x17, #(HpX + 16)]
    ldp x22, x23, [x17, #(HpX + 32)]
    ldp x24, x25, [x17, #(HpX + 48)]
    ldp x26, x27, [x17, #(HpX + 64)]
    ldp x28, x29, [x17, #(HpX + 80)]
    ldr x30, [x17, #(HpX + 96)]
    eret

// EL2 took an exception it has no use for. Returns to the call that was being made with what EL2
// found, for the kernel to panic with; if a guest was running, what the kernel finds is not its own
// state, but the panic is the best record there is.
hypFailed:
    mrs x17, tpidr_el2
    add sp, x17, #0x1000
    mrs x1, esr_el2
    mrs x2, elr_el2
    mrs x3, far_el2
    ldr x4, [x17, #HpHcr]
    msr hcr_el2, x4
    msr vttbr_el2, xzr
    str xzr, [x17, #HpGuest]
    ldp x15, x16, [x17, #HpElr]
    msr elr_el2, x15
    msr spsr_el2, x16
    mov x0, #FAILED
    eret

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Mac model: entry and exception vectors
 *   Desktop Tools
 **********************************************************/

// See README.md. QEMU starts processor 0 here at EL2, at address 0 in its flash, with the MMU off.
// The program is linked to run in the board's own RAM, so it first copies itself there.

.set FRAME_SIZE, (32 * 8)
.set STACK_SHIFT, 13

.section .text.start, "ax"
.global _start
_start:
    adr x0, _start
    ldr x1, =__image_start
    ldr x2, =__image_end
copy:
    ldp x3, x4, [x0], #16
    stp x3, x4, [x1], #16
    cmp x1, x2
    b.lo copy

    ldr x3, =__bss_end
clear:
    cmp x1, x3
    b.hs cleared
    stp xzr, xzr, [x1], #16
    b clear
cleared:
    dsb sy
    ic iallu
    isb

    ldr x1, =primary
    br x1

.text
primary:
    mov x0, xzr
    b common

// Where PSCI starts every other processor, at its physical address, with its number in x0.
.global secondary
secondary:
common:
    adr x1, vectors
    msr vbar_el2, x1

    // A stack for each processor, growing down from the next one's.
    adrp x1, stacks
    add x1, x1, :lo12:stacks
    add x2, x0, #1
    lsl x2, x2, #STACK_SHIFT
    add sp, x1, x2
    mov x29, xzr
    mov x30, xzr
    msr tpidr_el2, x0
    b modelMain

// Enters the kernel at EL1 with its MMU off: void enterKernel(uint64_t entry, uint64_t argument).
.global enterKernel
enterKernel:
    msr elr_el2, x0
    mov x0, #0x3c5
    msr spsr_el2, x0
    ldr x0, =0x30d00800
    msr sctlr_el1, x0
    mov x0, x1
    mov x1, xzr
    mov x2, xzr
    mov x3, xzr
    isb
    eret

.macro vector handler
    .balign 0x80
    sub sp, sp, #FRAME_SIZE
    stp x0, x1, [sp, #0]
    b \handler
.endm

.balign 0x800
vectors:
    .rept 8
    vector unexpected
    .endr
    vector trap
    .rept 7
    vector unexpected
    .endr

.macro save
    stp x2, x3, [sp, #16]
    stp x4, x5, [sp, #32]
    stp x6, x7, [sp, #48]
    stp x8, x9, [sp, #64]
    stp x10, x11, [sp, #80]
    stp x12, x13, [sp, #96]
    stp x14, x15, [sp, #112]
    stp x16, x17, [sp, #128]
    stp x18, x19, [sp, #144]
    stp x20, x21, [sp, #160]
    stp x22, x23, [sp, #176]
    stp x24, x25, [sp, #192]
    stp x26, x27, [sp, #208]
    stp x28, x29, [sp, #224]
    str x30, [sp, #240]
.endm

trap:
    save
    mov x0, sp
    bl handleTrap
    ldp x2, x3, [sp, #16]
    ldp x4, x5, [sp, #32]
    ldp x6, x7, [sp, #48]
    ldp x8, x9, [sp, #64]
    ldp x10, x11, [sp, #80]
    ldp x12, x13, [sp, #96]
    ldp x14, x15, [sp, #112]
    ldp x16, x17, [sp, #128]
    ldp x18, x19, [sp, #144]
    ldp x20, x21, [sp, #160]
    ldp x22, x23, [sp, #176]
    ldp x24, x25, [sp, #192]
    ldp x26, x27, [sp, #208]
    ldp x28, x29, [sp, #224]
    ldr x30, [sp, #240]
    ldp x0, x1, [sp, #0]
    add sp, sp, #FRAME_SIZE
    eret

unexpected:
    save
    mov x0, sp
    bl handleUnexpected
    b .

// What a processor without power does to its floating point registers.
.global loseFloatingPoint
loseFloatingPoint:
    .irp n, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15
    movi v\n\().16b, #0xad
    .endr
    .irp n, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31
    movi v\n\().16b, #0xad
    .endr
    ret

.bss
.balign 16
stacks:
    .space (16 << STACK_SHIFT)

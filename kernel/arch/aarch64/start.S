/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Kernel entry point
 *   Desktop Kernel Core Component
 **********************************************************/

// The firmware loads the arm64 boot-protocol image tools/mkarm64image.py builds at any multiple of
// 2 MB, and its header branches here with the MMU and caches off, at EL1 (EL2 if QEMU's machine has
// virtualization=on), with the devicetree's physical address in x0.
//
// Everything here reaches the image PC-relative, with adr and adrp, so it works at the physical
// address before the MMU is on, at the link address after, and wherever placeKernel moves the image
// (kernel/layout.md). Before the MMU is on, that is also how it learns where the image is. No
// compiled function may be called before the MMU is on: the small code model addresses code and data
// PC-relative, which works at the load address, but caches are off and llvm-libc's unaligned
// accesses would fault.

#include <arch/asmoffsets.h>

.extern _ZN7desktop6kernel4boot12InitialStackE
.extern _ZN7desktop6kernel4boot11BootTtbr0L0E
.extern _ZN7desktop6kernel4boot11BootTtbr0L1E
.extern _ZN7desktop6kernel4boot11BootTtbr0L2E
.extern _ZN7desktop6kernel4boot8KernelL1E
.extern _ZN7desktop6kernel4boot8KernelL2E
.extern _ZN7desktop6kernel19KernelPageDirectoryE
.extern _ZN7desktop6kernel4boot11placeKernelEmm
.extern _ZN7desktop6kernel4boot7startupEm
.extern _ZN7desktop6kernel4boot9ApStartupE
.extern _ZN7desktop6kernel4boot27applicationProcessorStartupEv
.extern exceptionVectors
.extern hypStubVectors
.extern HypervisorPresent
.extern HostExtensionsFixed
.extern _init

// TCR_EL1: T0SZ and T1SZ of 16 for a 48-bit address space in each half, 4 KB granules for both
// (TG0 encodes that as 0 and TG1 as 2; mixing them up gives a working TTBR0 and a dead TTBR1), and
// inner-shareable write-back walks. A1 is clear, so the ASID is TTBR0's. The physical address size
// and TCR_AS, where there are 16-bit ASIDs, are ORed in from ID_AA64MMFR0_EL1 below.
//
// 48 bits so the constants in kernel/include/kernel/memory.h mean the same as on x86-64: the kernel
// is linked in level 0 slot 511, and the regions kernel/layout.md places are in slots 256 to 510,
// none of which exist in a 39-bit space.
.set TCR_VALUE, 0xb5103510
.set TCR_AS, (1 << 36)

// MAIR_EL1, matching the attribute indices in <arch/pte.h>: normal write-back, normal
// non-cacheable, Device-nGnRnE, normal write-through, Device-nGnRE.
.set MAIR_VALUE, 0x4bb0044ff

.set SCTLR_M, (1 << 0)   // MMU enable
.set SCTLR_C, (1 << 2)   // data cache enable
.set SCTLR_SA, (1 << 3)  // stack alignment check
.set SCTLR_I, (1 << 12)  // instruction cache enable
.set SCTLR_UCT, (1 << 15) // CTR_EL0 readable at EL0
.set SCTLR_UCI, (1 << 26) // cache maintenance by address allowed at EL0

// User code that writes instructions, as a JIT does, reads the cache line sizes from CTR_EL0 and
// cleans and invalidates by address (compiler-rt's __clear_cache). Both trap at EL0 unless enabled
// here, and their reset values are architecturally unknown.
.set SCTLR_SET, (SCTLR_M | SCTLR_C | SCTLR_SA | SCTLR_I | SCTLR_UCT | SCTLR_UCI)

.set HCR_E2H_SHIFT, 34
.set HCR_APK_SHIFT, 40

.set PTE_TABLE, 3        // valid + table/page descriptor
.set BLOCK_SHIFT, 21     // 2 MB, what a level 2 block maps
.set INITIAL_STACK_SIZE, (0x600 * 8)

.text
.global _start
.type _start, @function
_start:
    // Save the devicetree pointer before anything can overwrite x0.
    mov x19, x0

    // Whether the kernel leaves hyp.S at EL2, and whether it could not because the processor keeps
    // VHE on, for HypervisorPresent and HostExtensionsFixed once .bss is in use.
    mov x23, xzr
    mov x24, xzr

    // Which processor this is, before there is a stack: zero for the one the firmware started, one
    // for processors the kernel starts. It decides the one-time steps below (zeroing .bss, filling
    // the two root tables, reading the devicetree) and which function is called at the end.
    mov x21, xzr
    b elCheck

// Entry point for secondary processors, started by PSCI or let out of a spin table with the MMU and
// caches off and nothing of the kernel set up. Everything needed is in StartApData, which the primary filled in before
// starting this processor and which is read below at its physical address.
.global secondaryEntry
.type secondaryEntry, @function
secondaryEntry:
    mov x19, xzr
    mov x21, #1

elCheck:
    mrs x0, CurrentEL
    lsr x0, x0, #2
    cmp x0, #2
    b.lo el1Entry

    // At EL2: set EL1 to AArch64, let it access the generic timers, zero the virtual offset so
    // virtual and physical counters agree, and stop trapping FP and SIMD, which the kernel needs
    // because it links llvm-libc's maths.
    mov x0, #(1 << 31)
    msr hcr_el2, x0
    isb
    msr cntvoff_el2, xzr

    // Apple's processors keep HCR_EL2.E2H set whatever is written to it. The two registers that say
    // what EL1 may use then have another layout, and so do most of the ones hyp.S writes, which has
    // only the usual one, so only its stub is left at EL2 and there are no guests.
    mrs x0, hcr_el2
    tbnz x0, #HCR_E2H_SHIFT, hostExtensions

    mrs x0, cnthctl_el2
    orr x0, x0, #3
    msr cnthctl_el2, x0
    mov x0, #0x33ff
    msr cptr_el2, x0
    mov x23, #1
    b el1Access

hostExtensions:
    mov x24, #1

    // With nothing at EL2 to take a trap, EL1 and EL0 are let use pointer authentication: its key
    // registers (APK) and its instructions (API). A processor without it ignores both bits.
    mov x0, #(1 << 31)
    orr x0, x0, #(3 << HCR_APK_SHIFT)
    msr hcr_el2, x0
    isb

    mrs x0, cnthctl_el2
    orr x0, x0, #(3 << 10)
    msr cnthctl_el2, x0
    mov x0, #(3 << 20)
    msr cptr_el2, x0

el1Access:

    // EL1 reads its MPIDR_EL1 and MIDR_EL1 from these whenever there is an EL2, and its translations
    // are tagged with this VMID, the kernel's (kernel/guests.md#aarch64).
    mrs x0, midr_el1
    msr vpidr_el2, x0
    mrs x0, mpidr_el1
    msr vmpidr_el2, x0
    msr vttbr_el2, xzr

    // The GIC's system registers at EL1, which the kernel uses rather than its memory-mapped ones.
    // ID_AA64PFR0_EL1.GIC is zero where the interrupt controller is something else and has none.
    mrs x0, id_aa64pfr0_el1
    ubfx x0, x0, #24, #4
    cbz x0, noGic
    mrs x0, S3_4_C12_C9_5
    mov x1, #0x9
    orr x0, x0, x1
    msr S3_4_C12_C9_5, x0
noGic:

    // Leave hyp.S's stub at EL2 for the kernel to call once it runs (<arch/hyp.h>). Its physical
    // address, which is where this runs.
    adrp x0, hypStubVectors
    add x0, x0, :lo12:hypStubVectors
    msr vbar_el2, x0

    // EL1h with all of DAIF masked, returning to the instruction after this block.
    mov x0, #0x3c5
    msr spsr_el2, x0
    adr x0, el1Entry
    msr elr_el2, x0
    eret

el1Entry:
    // Enable FP and SIMD at EL1 before any compiled code runs.
    mov x0, #(3 << 20)
    msr cpacr_el1, x0
    isb

    // Everything up to enabling the MMU is done once, by the primary. A secondary uses the tables
    // the primary left: the identity map that carries execution across enabling translation is
    // still in .bss, but the kernel root has since been replaced, so the secondary is given the
    // current one.
    cbnz x21, secondaryTables

    // Zero .bss. The page tables below live in it, so this comes first; the linker script gives its
    // size in eight-byte words for this loop.
    adrp x0, __bss_start
    add x0, x0, :lo12:__bss_start
    ldr x1, =__bss_words
    cbz x1, bssDone
bssLoop:
    str xzr, [x0], #8
    subs x1, x1, #1
    b.ne bssLoop
bssDone:

    // The boot tables name physical addresses, which are known only here: where the image was
    // loaded, and so where the tables themselves are.

    // TTBR0 identity-maps the 2 MB holding the instructions that turn translation on, so that the
    // ones after can still be fetched. startup() removes it.
    adrp x0, _ZN7desktop6kernel4boot11BootTtbr0L0E
    add x0, x0, :lo12:_ZN7desktop6kernel4boot11BootTtbr0L0E
    adrp x1, _ZN7desktop6kernel4boot11BootTtbr0L1E
    add x1, x1, :lo12:_ZN7desktop6kernel4boot11BootTtbr0L1E
    adrp x2, _ZN7desktop6kernel4boot11BootTtbr0L2E
    add x2, x2, :lo12:_ZN7desktop6kernel4boot11BootTtbr0L2E
    ldr x3, =BootBlock

    adr x4, enableTranslation
    ubfx x5, x4, #39, #9
    orr x6, x1, #PTE_TABLE
    str x6, [x0, x5, lsl #3]
    ubfx x5, x4, #30, #9
    orr x6, x2, #PTE_TABLE
    str x6, [x1, x5, lsl #3]
    ubfx x5, x4, #BLOCK_SHIFT, #9
    lsr x6, x4, #BLOCK_SHIFT
    orr x6, x3, x6, lsl #BLOCK_SHIFT
    str x6, [x2, x5, lsl #3]

    // Where the image is, for placeKernel, and what turns a physical address in it into the linked
    // one, which is where the primary enters it. The two agree in their low 21 bits.
    adrp x22, __executable_start
    ldr x20, =virtual_load_addr
    sub x20, x20, x22

    // The image where it was linked, a 2 MB block at a time.
    adrp x1, _ZN7desktop6kernel4boot8KernelL2E
    add x1, x1, :lo12:_ZN7desktop6kernel4boot8KernelL2E
    adrp x4, _end
    add x4, x4, :lo12:_end
    lsr x5, x22, #BLOCK_SHIFT
    lsl x5, x5, #BLOCK_SHIFT
mapImage:
    add x6, x5, x20
    ubfx x6, x6, #BLOCK_SHIFT, #9
    orr x7, x3, x5
    str x7, [x1, x6, lsl #3]
    add x5, x5, #(1 << BLOCK_SHIFT)
    cmp x5, x4
    b.lo mapImage

    // TTBR1 is the kernel's root and is not reloaded. Slot 511 holds the gigabyte the image is
    // linked in; placeKernel adds the Device gigabyte, and the rest once it has chosen where
    // everything goes.
    adrp x6, _ZN7desktop6kernel4boot8KernelL1E
    add x6, x6, :lo12:_ZN7desktop6kernel4boot8KernelL1E
    orr x1, x1, #PTE_TABLE
    str x1, [x6, #(511 * 8)]
    adrp x2, _ZN7desktop6kernel19KernelPageDirectoryE
    add x2, x2, :lo12:_ZN7desktop6kernel19KernelPageDirectoryE
    orr x6, x6, #PTE_TABLE
    str x6, [x2, #(511 * 8)]
    b tablesReady

secondaryTables:
    // The same identity map, but the kernel root the primary is currently using rather than the one
    // built above, and the image where it now runs: both in ApStartup, read at its physical address.
    adrp x0, _ZN7desktop6kernel4boot11BootTtbr0L0E
    add x0, x0, :lo12:_ZN7desktop6kernel4boot11BootTtbr0L0E

    adrp x3, _ZN7desktop6kernel4boot9ApStartupE
    add x3, x3, :lo12:_ZN7desktop6kernel4boot9ApStartupE
    ldr x2, [x3, #ApKernelRoot]
    ldr x20, [x3, #ApVirtualOffset]

tablesReady:
    ldr x1, =MAIR_VALUE
    msr mair_el1, x1

    // Use the hardware's physical address size: specifying more bits than implemented is a reserved
    // TCR encoding.
    mrs x4, id_aa64mmfr0_el1
    and x1, x4, #0xf
    ldr x3, =TCR_VALUE
    orr x1, x3, x1, lsl #32

    // ASIDBits is 2 for 16 bits and 0 for 8, where the bit asking for 16 is reserved.
    ubfx x4, x4, #4, #4
    cmp x4, #2
    b.ne tcrReady
    orr x1, x1, #TCR_AS
tcrReady:
    msr tcr_el1, x1

    msr ttbr0_el1, x0
    msr ttbr1_el1, x2
    isb

    // Make the tables visible before anything walks them, and discard whatever the firmware left in
    // the TLBs and instruction cache.
    dsb ishst
    tlbi vmalle1
    dsb ish
    ic iallu
    dsb nsh
    isb

    mrs x0, sctlr_el1
    ldr x1, =SCTLR_SET
    orr x0, x0, x1
    b enableTranslation

    // From here to the branch runs from the identity map, which has only the 2 MB this starts in:
    // the alignment keeps it from crossing into the next. x20 turns this code's physical address
    // into its virtual one: the link address for the primary, where the image now runs for a
    // secondary.
    .balign 64
enableTranslation:
    msr sctlr_el1, x0
    isb
    adr x0, highHalf
    add x0, x0, x20
    br x0

highHalf:
    adrp x0, exceptionVectors
    add x0, x0, :lo12:exceptionVectors
    msr vbar_el1, x0
    isb

    // No thread yet (currentThread), whatever stack the firmware kept here.
    msr sp_el0, xzr

    // The stand-in control block, which holds the protection level until this processor publishes
    // its own (adoptControlBlock): every lock reads and writes the level there, and the boot
    // processor allocates its block, taking the heap's lock to do so (kernel/interrupt-levels.md).
    adrp x0, _ZN7desktop6kernel17EarlyControlBlockE
    add x0, x0, :lo12:_ZN7desktop6kernel17EarlyControlBlockE
    msr tpidr_el1, x0

    // The stack grows down from the end of the array, and AAPCS64 requires 16-byte alignment (which
    // SCTLR_EL1.SA now enforces). A secondary gets its own stack, since the primary is still using
    // this one.
    cbz x21, primaryStack

    adrp x0, _ZN7desktop6kernel4boot9ApStartupE
    add x0, x0, :lo12:_ZN7desktop6kernel4boot9ApStartupE
    ldr x0, [x0, #ApStack]
    mov sp, x0

    // Zero the frame pointer and link register so unwinding stops at the first frame instead of
    // walking into firmware leftovers.
    mov x29, xzr
    mov x30, xzr

    // A secondary skips the rest: the constructors have run, and it starts the per-processor setup
    // rather than the kernel.
    bl _ZN7desktop6kernel4boot27applicationProcessorStartupEv
    b hang

primaryStack:
    adrp x0, _ZN7desktop6kernel4boot12InitialStackE
    add x0, x0, :lo12:_ZN7desktop6kernel4boot12InitialStackE
    mov x1, #INITIAL_STACK_SIZE
    add x0, x0, x1
    mov sp, x0
    mov x29, xzr
    mov x30, xzr

    // Choose where the image and the kernel's regions go, map them, and relocate the image to run
    // where it now is (kernel/layout.md). Returns how far that is from here.
    mov x0, x19
    mov x1, x22
    bl _ZN7desktop6kernel4boot11placeKernelEmm
    adr x1, slid
    add x1, x1, x0
    br x1

slid:
    // The vectors, control block and stack again, where the image now runs. Nothing on the stack is
    // needed.
    adrp x0, exceptionVectors
    add x0, x0, :lo12:exceptionVectors
    msr vbar_el1, x0
    isb

    adrp x0, _ZN7desktop6kernel17EarlyControlBlockE
    add x0, x0, :lo12:_ZN7desktop6kernel17EarlyControlBlockE
    msr tpidr_el1, x0

    adrp x0, _ZN7desktop6kernel4boot12InitialStackE
    add x0, x0, :lo12:_ZN7desktop6kernel4boot12InitialStackE
    mov x1, #INITIAL_STACK_SIZE
    add x0, x0, x1
    mov sp, x0
    mov x29, xzr
    mov x30, xzr

    adrp x0, HypervisorPresent
    strb w23, [x0, :lo12:HypervisorPresent]
    adrp x0, HostExtensionsFixed
    strb w24, [x0, :lo12:HostExtensionsFixed]

    // Static constructors, before any C++ that reads a dynamically initialized global.
    // KernelExecutable is one, and libunwind reaches it through dl_iterate_phdr, so a panic before
    // this prints no stack trace. The PC does the same at the same point, in startup.S.
    bl _init

    mov x0, x19
    bl _ZN7desktop6kernel4boot7startupEm

    // startup() does not return.
hang:
    wfe
    b hang
.size _start, . - _start

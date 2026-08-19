/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Kernel entry point
 *   Desktop Kernel Core Component
 **********************************************************/

// QEMU's virt loader places every PT_LOAD at its p_paddr and branches here with the MMU off, the
// caches off, the CPU at EL1 (EL2 if the machine was given virtualization=on), and the physical
// address of the devicetree in x0. The linker script derives the ELF entry point as
// _start - kernel_mapping_addr for exactly that reason: the image is linked high and entered low.
//
// So everything below the jump to the high half runs at a physical address and may name a symbol
// only as `symbol - kernel_mapping_addr`. Nothing here may call a compiled function: the small code
// model reaches code and data PC-relative, which happens to be correct while running at the load
// address, but anything that goes through an absolute address in .data.rel.ro would not be.

#include <arch/asmoffsets.h>

.extern _ZN7desktop6kernel4boot12InitialStackE
.extern _ZN7desktop6kernel4boot11BootTtbr0L0E
.extern _ZN7desktop6kernel4boot11BootTtbr0L1E
.extern _ZN7desktop6kernel4boot8KernelL1E
.extern _ZN7desktop6kernel10DirectMap3E
.extern _ZN7desktop6kernel19KernelPageDirectoryE
.extern _ZN7desktop6kernel4boot7startupEm
.extern _ZN7desktop6kernel4boot11StartApDataE
.extern _ZN7desktop6kernel4boot27applicationProcessorStartupEv
.extern exceptionVectors
.extern _init

// TCR_EL1: T0SZ and T1SZ of 16 for a 48-bit address space at each end, a 4 KB granule for both
// (TG0 encodes it as 0 and TG1 as 2 -- the two fields disagree, which is a classic way to program a
// working TTBR0 and a dead TTBR1), and inner-shareable write-back walks. The physical address size
// is ORed in from ID_AA64MMFR0_EL1 below rather than assumed.
//
// 48 bits and not the 39 the imported DesktopRPI code programmed. It is what makes the constants in
// kernel/include/kernel/memory.h mean the same thing here as on x86-64: kDirectMapBase is level 0
// slot 510 and the kernel mapping is slot 511, and neither exists in a 39-bit space.
.set TCR_VALUE, 0xb5103510

// MAIR_EL1, matching the attribute indices in <arch/pte.h>: normal write-back, normal
// non-cacheable, Device-nGnRnE, normal write-through.
.set MAIR_VALUE, 0xbb0044ff

.set SCTLR_M, (1 << 0)   // MMU enable
.set SCTLR_C, (1 << 2)   // data cache enable
.set SCTLR_SA, (1 << 3)  // stack alignment check
.set SCTLR_I, (1 << 12)  // instruction cache enable

.set PTE_TABLE, 3        // valid + table/page descriptor
.set INITIAL_STACK_SIZE, (0x600 * 8)

.text
.global _start
.type _start, @function
_start:
    // Before anything else, and this is the whole reason it is the first instruction: the imported
    // code read CurrentEL into x0 here and lost the devicetree pointer that the firmware had just
    // put there, which is why its main() took a dtb argument that was never anything but garbage.
    mov x19, x0

    // Which processor this is, in the only terms available before there is a stack: zero for the one
    // the firmware started and one for everything the kernel starts itself. What it decides is the
    // three things below that must happen exactly once -- zeroing .bss, filling in the two root
    // tables, and reading the devicetree -- and which function this ends up calling.
    mov x21, xzr
    b elCheck

// Where a secondary begins, entered by PSCI with the MMU off, the caches off, and nothing of the
// kernel's set up. Everything it needs is in StartApData, which the primary filled in before it
// asked for this processor and which is read below at its physical address.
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

    // At EL2. Let EL1 read and program the generic timers, give it a zero virtual offset so the
    // virtual and physical counters agree, tell it that EL1 is AArch64, and stop trapping the FP
    // and SIMD registers -- which are not optional, because the kernel links llvm-libc's maths.
    mrs x0, cnthctl_el2
    orr x0, x0, #3
    msr cnthctl_el2, x0
    msr cntvoff_el2, xzr

    mov x0, #(1 << 31)
    msr hcr_el2, x0

    mov x0, #0x33ff
    msr cptr_el2, x0

    // EL1h with all of DAIF masked, returning to the instruction after this block.
    mov x0, #0x3c5
    msr spsr_el2, x0
    adr x0, el1Entry
    msr elr_el2, x0
    eret

el1Entry:
    // FP and SIMD usable at EL1, before any compiled code runs.
    mov x0, #(3 << 20)
    msr cpacr_el1, x0
    isb

    // The distance every symbol below has to be moved by to become the physical address it is
    // currently reachable at.
    ldr x20, =kernel_mapping_addr

    // Everything from here to the MMU is the primary's to do once. A secondary comes up on the
    // tables it left behind, which is what makes the two paths one: the identity map that carries
    // the instruction stream across enabling translation is still built and still in .bss, and the
    // kernel's own root has been replaced since -- so the secondary is given the current one rather
    // than the one this code would install.
    cbnz x21, secondaryTables

    // Zero .bss where it actually is. The page tables filled in below live in it, so this has to
    // come first, and the linker script counts it in eight byte words for this loop.
    ldr x0, =__bss_start
    sub x0, x0, x20
    ldr x1, =__bss_words
    cbz x1, bssDone
bssLoop:
    str xzr, [x0], #8
    subs x1, x1, #1
    b.ne bssLoop
bssDone:

    // The root tables cannot be built at compile time: their entries hold the physical addresses of
    // other tables, and a linker-resolved address is not a constant expression. Everything below
    // the roots is constinit in boot_tables.cpp.

    // TTBR0 identity maps the gigabyte the kernel was loaded into, and exists only so that the
    // instruction after the MMU comes on can still be fetched. It is torn down in startup().
    ldr x0, =_ZN7desktop6kernel4boot11BootTtbr0L0E
    sub x0, x0, x20
    ldr x1, =_ZN7desktop6kernel4boot11BootTtbr0L1E
    sub x1, x1, x20
    orr x1, x1, #PTE_TABLE
    str x1, [x0]

    // TTBR1 is the kernel's own root and is never reloaded again: slot 510 is the direct map,
    // slot 511 covers kernel_mapping_addr and up.
    ldr x2, =_ZN7desktop6kernel19KernelPageDirectoryE
    sub x2, x2, x20
    ldr x1, =_ZN7desktop6kernel10DirectMap3E
    sub x1, x1, x20
    orr x1, x1, #PTE_TABLE
    str x1, [x2, #(510 * 8)]
    ldr x1, =_ZN7desktop6kernel4boot8KernelL1E
    sub x1, x1, x20
    orr x1, x1, #PTE_TABLE
    str x1, [x2, #(511 * 8)]

    b tablesReady

secondaryTables:
    // The same identity map, and the kernel root the primary is using rather than the one built
    // above. StartApData is a pointer, so this is two loads: the pointer at its physical address,
    // and then the field, whose value is a physical address already.
    ldr x0, =_ZN7desktop6kernel4boot11BootTtbr0L0E
    sub x0, x0, x20

    ldr x2, =_ZN7desktop6kernel4boot11StartApDataE
    sub x2, x2, x20
    ldr x2, [x2]
    sub x2, x2, x20
    ldr x2, [x2, #ApKernelRoot]

tablesReady:
    ldr x1, =MAIR_VALUE
    msr mair_el1, x1

    // The physical address size is the hardware's to state, not ours to assume: naming more bits
    // than the implementation has is a reserved TCR encoding.
    mrs x1, id_aa64mmfr0_el1
    and x1, x1, #0xf
    ldr x3, =TCR_VALUE
    orr x1, x3, x1, lsl #32
    msr tcr_el1, x1

    msr ttbr0_el1, x0
    msr ttbr1_el1, x2
    isb

    // Publish the tables before anything can walk them, and throw away whatever the firmware left
    // in the TLBs and the instruction cache. The imported code did none of this.
    dsb ishst
    tlbi vmalle1
    dsb ish
    ic iallu
    dsb nsh
    isb

    mrs x0, sctlr_el1
    mov x1, #(SCTLR_M | SCTLR_C | SCTLR_SA | SCTLR_I)
    orr x0, x0, x1
    msr sctlr_el1, x0
    isb

    // Translation is live and the identity map is what is holding this instruction stream up. An
    // absolute branch through the literal pool is what moves it to the high half.
    ldr x0, =highHalf
    br x0

highHalf:
    ldr x0, =exceptionVectors
    msr vbar_el1, x0
    isb

    // The stack grows down from the end of the array, and AAPCS64 requires it to be 16 byte
    // aligned -- which is also what SCTLR_EL1.SA above now enforces. A secondary was given one of
    // its own, because the primary is still standing on this one.
    cbz x21, primaryStack

    ldr x0, =_ZN7desktop6kernel4boot11StartApDataE
    ldr x0, [x0]
    ldr x0, [x0, #ApStack]
    b stackReady

primaryStack:
    ldr x0, =_ZN7desktop6kernel4boot12InitialStackE
    mov x1, #INITIAL_STACK_SIZE
    add x0, x0, x1

stackReady:
    mov sp, x0

    // Frame pointer and link register zeroed, so an unwind from the first frame terminates here
    // rather than walking into whatever the firmware left behind.
    mov x29, xzr
    mov x30, xzr

    // A secondary runs none of this: the constructors have run, and what it starts is the
    // per-processor half rather than the kernel.
    cbnz x21, secondaryStartup

    // Static constructors, before any C++ that could read a global with a dynamic initializer.
    // KernelExecutable is one, and libunwind reaches it through dl_iterate_phdr, so a panic before
    // this point prints no stack trace. The PC does the same thing at the same point, in startup.S.
    bl _init

    mov x0, x19
    bl _ZN7desktop6kernel4boot7startupEm
    b hang

secondaryStartup:
    bl _ZN7desktop6kernel4boot27applicationProcessorStartupEv

    // startup() does not return.
hang:
    wfe
    b hang
.size _start, . - _start

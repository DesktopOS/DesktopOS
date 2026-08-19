# aarch64

Builds and boots on the QEMU `virt` board. Not at parity with x86-64: what works is listed below,
and what does not is the rest of the kernel.

    meson setup build-arm64 --cross-file cross/aarch64-elf.ini
    ninja -C build-arm64 run

The cross file is the only thing that selects an architecture. Everything else -- the target triple,
the flag groups, the cross tool prefix, the `arch/` and `machine/` directories, the linker script and
the QEMU command line -- is derived from its `cpu_family`, and the `machine` option defaults to the
one board that goes with it. Ring three is not built for this architecture yet, so an aarch64
configuration builds the kernel and nothing above it.

## Where the port is

| | |
|---|---|
| Entry, EL2→EL1 descent, MMU, high half | works |
| PL011 console and `DbgPrintf` | works |
| Devicetree located and validated | works |
| Exception vectors, ESR decode, trap frame | works |
| Stack traces through a fault | works |
| Physical memory map from the devicetree | works |
| Page database, direct map | works |
| TLB maintenance | works |
| Paging against `kernel/memory/` | works |
| Kernel address space, per-segment permissions | works |
| Kernel heap | works |
| GICv3, interrupt dispatch | works |
| Generic timer, monotonic clock, PL031 wall clock | works |
| Timer queue, `sleep` | not started -- needs the scheduler |
| Interrupt protection level (ICC_PMR_EL1) | works |
| Context switch, scheduler, idle thread | not started |
| SMP, user mode, syscalls, boot archive | not started |

The next piece is the context switch: `asmoffsets.cpp` already names what it needs, and a
`ProcessorControlBlock` in `TPIDR_EL1` is what `currentThread()` is waiting on. `requestTimer` and
`sleep` panic until that exists, because both are queue operations that need a thread to block.

## What is worth knowing before adding to it

**The virtual layout is the same as the PC's, deliberately.** `kernel_mapping_addr` is
`0xffffffff80000000` and `kDirectMapBase` is `0xffffff0000000000`, which with a 48-bit VA and a 4 KB
granule are TTBR1 level 0 slots 511 and 510. That is why `kernel/include/kernel/memory.h` needs no
architecture conditionals, and it is the reason `start.S` programs TCR for 48 bits and not the 39
the imported code used.

**The gigabyte below `kernel_mapping_addr` is a Device block.** On this board everything under RAM
is MMIO, so one descriptor in `KernelL1` makes any of it reachable at physical address plus
`kernel_mapping_addr` from the moment the MMU is on. The PL011 is at `0xffffffff89000000`. This is
what lets the console and the vector stub work before there is a memory manager, and it is worth
preserving.

**QEMU does not put the devicetree in `x0`.** It builds one, but only passes the pointer when it
booted through the Linux arm64 protocol; given an ELF it takes the bare-metal path and enters with
the registers cleared, leaving the blob at the base of RAM padded to a full megabyte. See
`machine/qemuarm64/devicetree.cpp`. That padding is why the kernel loads at `0x40200000`.

**There is no recursive self map, and there should not be one.** TTBR1 gives the kernel a translation
root of its own, so a page table walk goes through the direct map -- which is what `findUserPte`
already does on both ports -- and creating a user address space allocates an empty root rather than
copying the kernel's half into it.

**The kernel's root table changes once.** `start.S` comes up on two block descriptors, and the image
has to be remapped a page at a time to give each program header its own permissions — which a block
cannot be split into a table for, because break-before-make means invalidating the very instruction
stream doing the invalidating. So `archPrepareKernelAddressSpace` builds a second root beside the
first, everything reserved or mapped from then on goes into it, and
`archActivateKernelAddressSpace` installs it with one write to TTBR1. The x86-64 port does the same
thing by repointing its self map.

**TLB maintenance is explicit and broadcast.** Every page table write needs
`dsb ishst; tlbi ...is; dsb ish; isb` around it, which x86-64 never had to express. In exchange the
inner-shareable TLBI reaches every processor in hardware, so the shootdown IPI and its batching
threshold have no counterpart here.

**`Irql` is `ICC_PMR_EL1`, and the polarity inverts.** In the GIC a lower priority value is a more
important interrupt, and the mask excludes everything numerically greater than or equal to itself,
so raising the protection level *lowers* the mask. `priorityForIrql` in `<arch/gic.h>` is the one
place that is written down, and it is used both to set the mask and to give an interrupt its
priority, so the two cannot drift apart.

The mask has to hold something sensible before the first lock in the boot path, which is why
`initializeExceptionHandling` calls `initializeInterruptProtection` -- ICC_PMR_EL1 resets to zero,
zero admits nothing, so it reads back as the highest level and every raise looks like an attempt to
lower one. The first allocation in `archPrepareKernelAddressSpace` is what finds that out.

**`PSTATE.I` is the master switch and stays clear.** What decides whether an interrupt is delivered
is the priority mask; a second switch that also had to be open would be a second thing to get wrong.
Only the tail of a panic and the wait in the idle loop set it. QEMU starts a processor with the
whole of DAIF masked, so it has to be cleared once — `initializeInterruptController` does it.

**`-mgeneral-regs-only` is not usable.** The kernel flag group reaches `kernel_libc`, and llvm-libc's
maths cannot compile without floating point, so an interrupt can always land on code using the FP and
SIMD registers. The trap frame saves them, as it does on x86-64.

## The Raspberry Pi

`kernel/machine/raspi4b/` is the other half of the DesktopRPI import and is still uncompiled. It is
kept because its PL011, GPIO and VideoCore mailbox code is the starting point for that board.

Do not reuse its `linker.ld`: it discards `.eh_frame`, and this kernel unwinds. Do not reuse its
`pl011_uart.cpp` for the virt board either -- it drives a Pi 4 peripheral window and carries its own
copy of the `__llvm_libc_stdio_*` hookup, which would collide with `kernel/runtime/interop.cpp`.

Provenance for both trees: DesktopRPI at `50c7f77` (2025-07-27), imported by `2f696c35`. Its
`arch/arm64/mm/` was a second memory manager and has been deleted; `kernel/memory/` is the only one.

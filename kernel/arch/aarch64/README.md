# aarch64

Builds and boots on the QEMU `virt` board, runs ring three, and supports the same user-space driver
stack as x86-64. QEMU is the acceptance machine; Raspberry Pi machine bring-up remains separate.

    meson setup build-aarch64 --cross-file cross/aarch64-elf.ini
    ninja -C build-aarch64 run

The cross file is the only thing that selects an architecture. Everything else -- the target triple,
the flag groups, the cross tool prefix, the `arch/` and `machine/` directories, the linker script and
the QEMU command line -- is derived from its `cpu_family`, and the `machine` option defaults to the
one board that goes with it.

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
| GICv3, wired interrupts, ITS and GICv2m message interrupts | works |
| Generic timer, monotonic clock, PL031 wall clock | works |
| Interrupt protection level (ICC_PMR_EL1) | works |
| Context switch, scheduler, idle thread | works |
| Timer queue, `sleep`, thread termination | works |
| User address spaces, faults, system calls | works |
| Boot archive, `Loader`, ring three | works |
| Dynamic linking, thread-local storage | works |
| SMP | works |

`tools/run.py test aarch64 --headless` reaches the same end state as x86-64 on four processors. The
virtio-mmio devices provide the normal disks and display, PCI ECAM publishes xHCI, and the test suite
exercises boot-attached and hot-plugged USB storage through an external hub.

**`-Dqemu_hardware_acceleration=true` runs the guest on the host processor, and it is worth doing for
what it finds rather than for speed.** On Apple silicon it adds `accel=hvf` and `-cpu host`, and the
caches, the memory ordering and the speculation stop being an emulator's idea of them: the virtual
timer and the `isb` in `Pte::update` are both there because running this way found them, and neither
is visible under TCG. Message interrupts then come from a GICv2m frame, since a hardware vGIC has no
translation service, which is what `msi=gicv2m` on the QEMU line is for and all it is for.

It is off by default because it is slower here: a test run takes 25 seconds against 17. Guest code
does run faster -- the launch benchmark is 44 ms against 52 -- so what costs more is everything that
leaves the guest, where a device register a driver touches is a trap here and a function call under
emulation.

**Which device work, though, is not settled, and one obvious answer has been ruled out.** The block
cache in `library/filesystem` removed 97% of the volume transfers a run makes -- 182,655 of them
became 4,964 -- and the ratio between the two did not move at all. Whatever the remaining 1.5x is,
it is not the volume. Giving the block devices IOThreads makes it worse rather than better, which
also fits: without an `ioeventfd` equivalent, and macOS offers none, a queue notification cannot
reach an IOThread without going through the main loop first anyway.

Where it is *not* is unmapping, which is worth writing down because the code used to assume the
opposite. `releaseUserPages` invalidated one page at a time on the grounds that the hardware
broadcasts a TLBI so a batch had nothing to save -- true of the TLBI and false of the
`dsb ishst; tlbi; dsb ish; isb` around it, three of whose four barriers wait for every processor.
Batching thirty-two pages to a pass takes the function from about 112 ms of a run to about 52 ms.
That is a real halving and it is not where the accelerator gap lives: ending a process that holds
93,000 pages takes 0.41 seconds under emulation and 0.98 here, and this function is 52 ms of it. The
rest is the machinery of destroying a process rather than the pages.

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

**The kernel is booted as a flat image, not as the ELF the same loader would also accept.** Given an
ELF, QEMU takes a bare-metal path: it places each `PT_LOAD` at its `p_paddr`, enters at `e_entry`
with every register cleared, and skips the Linux-specific fix-ups — so there is no devicetree
pointer in `x0` and no `linux,initrd-start` in `/chosen`, which means a kernel booted that way can be
given a ramdisk and has no way to find out where it is. `tools/mkarm64image.py` wraps the ELF in the
sixty-four byte header the architecture's own boot protocol describes, and taking that path is what
makes the loader hand over both.

The wrapper exists because the header has to be the first bytes of the image — the loader enters at
exactly the address it placed them at — and the kernel's own ELF header and program headers are the
first bytes of its first loadable segment, which it reads out of memory for the unwinder and for the
map it builds of itself. So the boot header goes at `0x40100000` with its own padding, and the
kernel's bytes land at `0x40200000` exactly as an ELF loader would have put them.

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

**A processor is started by asking the firmware, not by placing a trampoline.** The secondary cores
are held powered off until the kernel issues a PSCI `CPU_ON` naming an address to start at, which is
the opposite of the x86-64 arrangement where the trampoline has to exist at a real-mode address
before the INIT-SIPI that jumps to it -- `archReserveBootPages` has nothing to reserve here. The
conduit and the function identifier are read from `/psci` rather than assumed, and the processors
themselves from `/cpus`, whose `reg` is the affinity in `MPIDR_EL1`: the same value a `CPU_ON` names
a processor by, the interrupt controller routes to, and `ICC_SGI1R_EL1` targets.

A secondary comes up through `start.S` alongside the primary. What it skips is what must happen
once -- zeroing `.bss` and building the two root tables -- and what it needs instead is in
`ApStartupData`, read at its physical address because the MMU is off: a stack, and the kernel's
translation root, which is *not* `KernelPageDirectory` but the one boot replaced it with.

**Each processor has its own redistributor, and it has to find it.** `GICR_TYPER` reports the
affinity a frame belongs to, so the walk matches that against `MPIDR_EL1` rather than indexing the
region by processor number: which frame belongs to which processor is the hardware's to say, and
every frame answers, so indexing wrongly programs the wrong one silently. Everything private to a
processor goes with it -- the wake protocol, the CPU interface, the software generated interrupts,
and the generic timer's comparator and private interrupt -- so a secondary does all of it again and
none of it for anyone else.

**TLB maintenance is explicit and broadcast.** Every page table write needs
`dsb ishst; tlbi ...is; dsb ish; isb` around it, which x86-64 never had to express. In exchange the
inner-shareable TLBI reaches every processor in hardware, so the shootdown IPI and its batching
threshold have no counterpart here. What does have one is `abandonAddressSpace`: getting a processor
off tables that are about to be freed is not a translation being invalidated but a register being
reloaded, and only that processor can do it.

Publishing a *new* kernel mapping needs a barrier of its own, and it is the one an emulator will
never make you find. A processor may walk a table speculatively, and a walk that ended in a
translation fault can still be in the pipeline when the entry that would have satisfied it is
written -- so without a context synchronization event the instruction that started that walk takes
the fault it already resolved. `Pte::update` ends a valid kernel entry with `dsb ishst; isb` for
that reason. A user mapping does not pay for it because the return to EL0 is that event.

**Thread-local storage is variant I, and the compiler asks for it through descriptors.** The blocks
sit above the thread pointer where x86-64 puts them below, and the control block ends
`TP_TCB_OFFSET` past it rather than beginning at it -- `library/base/arch/<cpu_family>/tcb.h` is the
one place either fact is written down, and both the `TcbSet` sysdep and `__rtld_allocateTcb` go
through it. The executable's block is assigned before any library's on both architectures, because a
non-position-independent program's own thread-locals are local-exec and the linker has already
resolved them against the offset the ABI gives the first block.

This clang has no `-mtls-dialect` for AArch64 and emits `R_AARCH64_TLSDESC` rather than the module
and offset pair x86-64 gets. A descriptor is two words -- a function and its argument -- and the
program calls the function to get the offset. Nothing here loads objects after start-up, so every
descriptor is bound to `__desktop_tlsdesc_static` in `library/base/arch/`, which returns the second
word. Its calling convention is the descriptor's own rather than AAPCS64: everything but `x0` belongs
to the caller, which is why it is two instructions of assembly and not a C function.

**`Irql` is `ICC_PMR_EL1`, and the polarity inverts.** In the GIC a lower priority value is a more
important interrupt, and the mask excludes everything numerically greater than or equal to itself,
so raising the protection level *lowers* the mask. `priorityForIrql` in `<arch/gic.h>` is the one
place that is written down, and it is used both to set the mask and to give an interrupt its
priority, so the two cannot drift apart.

The mask has to hold something sensible before the first lock in the boot path, which is why
`initializeExceptionHandling` calls `initializeInterruptProtection` -- ICC_PMR_EL1 resets to zero,
zero admits nothing, so it reads back as the highest level and every raise looks like an attempt to
lower one. The first allocation in `archPrepareKernelAddressSpace` is what finds that out.

**PCI messages arrive through one of two controllers, and nothing above them knows which.** Both are
reached through the `MessageInterruptController` struct in `<arch/gic.h>`, installed by whichever
initialized; the machine layer reads the PCI host bridge's `msi-map` and takes whichever controller
it points at.

An ITS translates. The devicetree supplies an `arm,gic-v3-its` node, initialization allocates the
command queue, LPI property and per-processor pending tables, creates the boot processor's
collection, and reserves thirty-two logical message lines at LPI 8192. Each allocation includes the
PCI requester ID, from which the kernel creates the ITS device and interrupt translation table and
issues MAPD/MAPC/MAPTI/SYNC commands. Delivered LPIs map back to the architecture-independent
interrupt objects used on x86-64. Logical message mask and acknowledgement remain no-ops because an
MSI is an edge-like memory write rather than an asserted wire.

A GICv2m frame does not. `arm,gic-v2m-frame` names a frame whose `MSI_TYPER` states which shared
interrupts it owns; a device writes one of those numbers into `SETSPI_NS` and the distributor raises
it. So the logical line is the interrupt, the requester ID is unused, and `enableInterrupt`,
`maskInterrupt` and `dispatchInterrupt` need no case for it at all -- which is the whole of why
`v2m.cpp` is a hundred lines against `its.cpp`'s four hundred. It is what a guest gets when the
interrupt controller is a hypervisor's own, because there is then no translation service to give.

The shared PCI helper enables memory decoding and bus mastering and programs one MSI-X vector with
MSI fallback. Virtio PCI and xHCI use it without knowing whether the returned message address is an
x86 APIC address or an ITS translator address.

**`PSTATE.I` is the master switch and stays clear.** What decides whether an interrupt is delivered
is the priority mask; a second switch that also had to be open would be a second thing to get wrong.
Only the tail of a panic and the wait in the idle loop set it. QEMU starts a processor with the
whole of DAIF masked, so it has to be cleared once — `initializeInterruptController` does it.

**A synchronous exception has to re-enable interrupts, and an interrupt must not.** Taking any
exception sets `PSTATE.I` whatever the priority mask says. That is right for an interrupt, which is
already inside a handler the GIC's running priority is keeping others out of; it is wrong for a
system call or a fault, which are the interrupted code carrying on and which block, allocate and ask
the scheduler to choose again. A wait that asks from behind a closed `PSTATE.I` is never
descheduled — the interrupt it raises on itself arrives after the return to EL0, by which time the
wait has given up and reported a timeout it never took. `exceptionDispatch` clears it once, for the
synchronous vector only. The x86-64 port says the same thing by giving `int 0x80` a trap gate rather
than an interrupt gate.

**Both software generated interrupts are at dispatch level, and the scheduler's deliberately not
above it.** Raising to dispatch has to keep the scheduler out as well as deferred calls, because the
scheduler's own lock is a dispatch-level lock -- an interrupt that preempts the code holding it and
then asks for it again is a deadlock on one processor. The x86-64 port arranges the same thing by
giving the two adjacent vectors in one priority class (`0x20` and `0x21`).

**`-mgeneral-regs-only` is not usable.** The kernel flag group reaches `kernel_libc`, and llvm-libc's
maths cannot compile without floating point, so an interrupt can always land on code using the FP and
SIMD registers. The trap frame saves them, as it does on x86-64.

## The Raspberry Pi

`kernel/machine/raspi4b/` is the other half of the DesktopRPI import and is still uncompiled. It is
kept because its PL011, GPIO and VideoCore mailbox code is the starting point for that board.

The USB host driver accepts a standards-compliant platform-MMIO xHCI controller and therefore does
not depend on PCI. This preserves the interface needed by modern Raspberry Pi hardware, but this
work does not add a Raspberry Pi boot target, firmware integration or board-specific xHCI setup.

Do not reuse its `linker.ld`: it discards `.eh_frame`, and this kernel unwinds. Do not reuse its
`pl011_uart.cpp` for the virt board either -- it drives a Pi 4 peripheral window and carries its own
copy of the `__llvm_libc_stdio_*` hookup, which would collide with `kernel/runtime/interop.cpp`.

Provenance for both trees: DesktopRPI at `50c7f77` (2025-07-27), imported by `2f696c35`. Its
`arch/arm64/mm/` was a second memory manager and has been deleted; `kernel/memory/` is the only one.

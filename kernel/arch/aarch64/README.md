# AArch64 port

The supported machine is QEMU `virt`. It runs the kernel, SMP scheduler, user-space
programs, dynamic linking and the same driver stack as x86-64. Raspberry Pi bring-up
is incomplete.

```sh
tools/run.py test aarch64 --headless
tools/run.py production aarch64
```

The cross file's `cpu_family` selects architecture sources and toolchain settings;
the `machine` option selects the board. Test and production builds use separate
directories. The headless suite exercises virtio-MMIO devices and PCI xHCI, including
USB storage removal and reinsertion through a hub.

On Apple silicon, the Meson option `qemu_hardware_acceleration=true` selects HVF and
`-cpu host`. This also uses GICv2m message interrupts. Acceleration changes both CPU
execution and device-access overhead, so compare performance only with equivalent
settings. Hardware execution is useful for detecting ordering issues hidden by TCG.

## Boot and address spaces

QEMU boots a flat image produced by `tools/mkarm64image.py`. The ARM64 boot header
selects QEMU's Linux boot-protocol path, which supplies the devicetree in `x0` and
initrd properties under `/chosen`. The wrapper preserves the kernel ELF headers
used for segment mappings and unwinding. The boot header is placed at `0x40100000`
and kernel bytes at `0x40200000`.

This is the protocol a Raspberry Pi's firmware also produces, which is why the
architecture stays on it rather than moving to UEFI as the PC has. See
[boot.md](../../boot.md).

The virtual layout uses `kernel_mapping_addr = 0xffffffff80000000` and
`kDirectMapBase = 0xffffff0000000000`, with 48-bit virtual addresses and 4 KiB pages.
Early block mappings make the low MMIO region, including PL011, accessible before
memory-manager initialization.

TTBR1 holds the kernel root; user page tables are reached through the direct map
and need no recursive self-map. `archPrepareKernelAddressSpace` builds a replacement
kernel root with per-segment permissions, and `archActivateKernelAddressSpace`
installs it. Replacing the root avoids breaking the active instruction mapping
while splitting an early block mapping.

Secondary processors are started with PSCI `CPU_ON`. The devicetree supplies CPU
affinities and the PSCI conduit. `ApStartupData` carries the stack and the active
kernel root to secondary startup code, which skips primary-only initialization.

Stopping the machine is PSCI as well: `SYSTEM_OFF` and `SYSTEM_RESET`, in
[machine/qemuarm64/power.cpp](../../machine/qemuarm64/power.cpp), reached through
`systemPower`. Their function identifiers are fixed by the specification rather
than named by the devicetree, which is the difference from `CPU_ON`. The conduit
is the one `startProcessors` established, so nothing may ask before the processors
have been counted.

## Translation and interrupt ordering

TLB invalidation uses the required store, invalidation and completion barriers.
Inner-shareable TLBI operations reach other processors, so normal invalidation
needs no software shootdown IPI. `abandonAddressSpace` still requires another
processor to stop using a root before its tables are freed.

Publishing a new valid kernel mapping includes `dsb ishst; isb` in `Pte::update`
to synchronize subsequent execution with table writes. User mappings receive a
context synchronization event on return to EL0. Do not remove these barriers based
only on emulator results.

`Irql` maps to `ICC_PMR_EL1` through `priorityForIrql`; raising protection lowers
the numeric GIC mask. Initialize that mask before boot code takes locks. Scheduler
and deferred-call SGIs both run at dispatch level so they cannot preempt a holder
of the scheduler's dispatch-level lock.

Normal interrupt masking uses the priority mask. `PSTATE.I` must be cleared during
initialization and synchronous exception handling: syscall and fault paths may
block and need scheduler interrupts. Hardware interrupt handlers retain their
exception-entry masking. Panic and idle paths also control the master mask.

The trap frame saves FP/SIMD registers because kernel runtime code may use them;
`-mgeneral-regs-only` cannot be applied to the entire kernel runtime.

## Interrupt controllers

Each CPU locates its redistributor by matching `GICR_TYPER` affinity to `MPIDR_EL1`.
It initializes its private interrupts, CPU interface and timer locally.

`MessageInterruptController` in `<arch/gic.h>` abstracts two PCI MSI paths:

- ITS: devicetree `msi-map` identifies the translation service. The kernel maintains
  its command queue, LPI property/pending tables and per-requester translation tables.
  Logical message lines map to LPIs starting at 8192.
- GICv2m: the frame advertises an SPI range; the device writes the allocated SPI
  number to `SETSPI_NS`. Requester identity is not used for translation.

The PCI helper receives an address/data pair and programs MSI-X or MSI without
controller-specific code in each driver. See [drivers/README.md](../../../drivers/README.md).

## Thread-local storage

AArch64 uses TLS variant I, with blocks above the thread pointer. The TCB offset is
defined in `library/base/arch/aarch64/tcb.h`; allocation and thread-pointer setup
must use the same layout. The executable's local-exec block is assigned first.

The compiler emits `R_AARCH64_TLSDESC`. The Loader binds descriptors to the static
resolver because objects are all known at startup. The resolver's calling convention
preserves everything except `x0`, and its implementation is assembly rather than an
ordinary AAPCS64 function. See [loader.md](../../../library/loader.md).

## Raspberry Pi sources

`kernel/machine/raspi4b` remains uncompiled. Its PL011, GPIO and VideoCore mailbox
code is retained for board bring-up. Platform-MMIO xHCI support alone does not
provide a Pi boot target or board-specific controller setup.

Do not reuse its linker script unchanged: it discards `.eh_frame`, which this kernel
needs for unwinding. Its PL011 source also contains runtime hooks that would collide
with `kernel/runtime/interop.cpp`.

The imported source came from DesktopRPI at `50c7f77` (2025-07-27), in commit
`2f696c35`. The shared `kernel/memory` implementation replaces the imported memory
manager.

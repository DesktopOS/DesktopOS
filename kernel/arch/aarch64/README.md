# AArch64 port

The supported machine is QEMU `virt`. It runs the kernel, SMP scheduler, user-space
programs, dynamic linking and the same driver stack as x86-64. Raspberry Pi bring-up
is incomplete.

```sh
tools/run.py test aarch64 --headless
tools/run.py production aarch64
```

The cross file's `cpu_family` selects architecture sources and toolchain settings;
the `machine` option selects the board. One build directory makes both modes' media
(see [building.md](../../../building.md#the-build-directories)). The headless suite exercises virtio-MMIO devices and PCI xHCI, including
USB storage removal and reinsertion through a hub.

On Apple silicon, the Meson option `qemu_hardware_acceleration` (on by default) selects
HVF and `-cpu host`; elsewhere, or set to false, QEMU emulates the processor with TCG.
HVF also uses GICv2m message interrupts. Acceleration changes both CPU execution and
device-access overhead, so compare performance only with equivalent settings. Hardware
execution is useful for detecting ordering issues hidden by TCG.

`tools/run.py test aarch64 --headless` on an Apple M4 Mac mini (10 cores, 16 GB, Homebrew
QEMU 11.1.2), measured 2026-10-23 after a warm-up build, two runs each: 107.5 s wall
under HVF, 198 s under TCG.

## Boot and address spaces

QEMU boots the flat image `tools/mkarm64image.py` produces, through the arm64 Linux
boot protocol described in [boot.md](../../boot.md#the-arm-boards). This is the
protocol a Raspberry Pi's firmware also produces, which is why the architecture
stays on it rather than moving to UEFI as the PC has. The boot header is placed at
`0x40100000` and kernel bytes at `0x40200000`.

The image is linked at `kernel_mapping_addr = 0xffffffff80000000` plus its physical
address, with 48-bit virtual addresses and 4 KB pages, and the virtual layout is the
PC's: boot moves the image and places the direct map, the pool and the early devices
at random in the kernel half ([layout.md](../../layout.md)). The early devices here are
the gigabyte of physical address space below RAM as Device memory, which start.S maps
at `kernel_mapping_addr` and boot again at its chosen place, so the low MMIO region,
including PL011, is accessible before memory-manager initialization.

TTBR1 holds the kernel root; user page tables are reached through the direct map
and need no recursive self-map. `archPrepareKernelAddressSpace` builds a replacement
kernel root with per-segment permissions, and `archActivateKernelAddressSpace`
installs it. Replacing the root avoids breaking the active instruction mapping
while splitting an early block mapping.

Secondary processors are started with PSCI `CPU_ON`. The devicetree supplies CPU
affinities and the PSCI conduit. `ApStartupData` carries the stack, the active
kernel root and where the image runs to secondary startup code, which skips
primary-only initialization.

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
the numeric GIC mask. The level itself is kept in the control block, and the mask
follows it only from `kDevice` up ([interrupt levels](../../interrupt-levels.md)), so
`initializeInterruptProtection` writes the mask itself, before boot code takes a lock
at a device level. Scheduler and deferred-call SGIs both belong to dispatch level, so
one arriving at dispatch level or above is held in software until the level drops,
and neither preempts a holder of the scheduler's dispatch-level lock.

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
  its command queue, LPI property tables and per-requester translation tables, and
  gives every redistributor, up to eight, a pending table and a collection of its
  own while the boot processor sets the ITS up, before the others start. Logical
  message lines map to LPIs starting at 8192. Each LPI is mapped to the boot
  processor's collection and then moved (`MOVI`) to the collection of the processor
  the driver asked for.
- GICv2m: the frame advertises an SPI range; the device writes the allocated SPI
  number to `SETSPI_NS`. Requester identity is not used for translation. The
  distributor routes the SPI (`GICD_IROUTER`) to the processor the driver asked for.

The PCI helper receives an address/data pair and programs MSI-X or MSI without
controller-specific code in each driver. See [drivers/README.md](../../../drivers/README.md).

Either controller reports the page messages are written into
(`messageInterruptDoorbell`). Behind the virt board's SMMUv3 a message is translated
like any other write, so the kernel maps that page into every translated device's
tables at its own address; see [kernel/iommu.md](../../iommu.md).

## Thread-local storage

User-space TLS layout, descriptor resolution and thread storage lifetime are described
in [loader.md](../../../library/loader.md#thread-local-storage). The kernel saves and
restores `TPIDR_EL0` as part of each thread's context.

## Raspberry Pi sources

`kernel/machine/raspi4b` remains uncompiled. Its PL011, GPIO and VideoCore mailbox
code is retained for board bring-up. Platform-MMIO xHCI support alone does not
provide a Pi boot target or board-specific controller setup.

Do not reuse its linker script unchanged: it discards `.eh_frame`, which this kernel
needs for unwinding. Its PL011 source also contains runtime hooks that would collide
with `kernel/runtime/interop.cpp`.

The source was imported from DesktopRPI at `50c7f77` (2025-07-27).

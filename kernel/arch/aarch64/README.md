# AArch64 port

The supported machine is QEMU `virt`. It runs the kernel, SMP scheduler, user-space
programs, dynamic linking and the same driver stack as x86-64. The same kernel has what an
Apple silicon Mac's processors, interrupt controller, serial port and watchdog need, for
an M1 Pro, and [the Mac model](../../../tools/macmodel/README.md) runs it on a stand-in for
one. Machines with UEFI firmware and a devicetree start it through the
[EFI loader](../../boot.md#the-efi-loader).

```sh
tools/run.py test aarch64 --headless
tools/run.py test aarch64 --headless --mac
tools/run.py production aarch64
```

The cross file's `cpu_family` selects architecture sources and toolchain settings; the
`machine` option selects [machine/arm64](../../machine/arm64), which learns which board it
is on from the devicetree. One build directory makes both modes' media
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
boot protocol described in [boot.md](../../boot.md#the-arm-machines), which can load the
image at any multiple of 2 MB. start.S finds out where that was and fills the boot
page tables from it.

The image is linked in the last gigabyte of the address space, with 48-bit virtual
addresses and 4 KB pages, and the virtual layout is the PC's: boot moves the image and
places the direct map, the pool and the early devices at random in the kernel half
([layout.md](../../layout.md)). The early devices here are the gigabyte of physical
address space that has the serial port in it, as Device memory. The boot tables map one at
`kLinkMappingBase` and again at its chosen place, so the console works before the memory
manager does. Everything else is mapped once the pool exists (`mapDeviceRegisters`).

TTBR1 holds the kernel root; user page tables are reached through the direct map
and need no recursive self-map. `archPrepareKernelAddressSpace` builds a replacement
kernel root with per-segment permissions, and `archActivateKernelAddressSpace`
installs it. Replacing the root avoids breaking the active instruction mapping
while splitting an early block mapping.

The devicetree supplies the processors' affinities and how each is started: with PSCI's
`CPU_ON`, or, where its `enable-method` is `spin-table`, as a Mac's are, by writing the
entry point to the address it waits on. `ApStartupData` carries the stack, the active
kernel root and where the image runs to secondary startup code, which skips
primary-only initialization.

When the kernel is entered at EL2 it keeps a small part there and runs guests, unless
the processor cannot turn VHE off ([guests.md](../../guests.md#aarch64)); its own timer
is then the physical one rather than the virtual one, which guests have. QEMU gives the
machine EL2 under TCG, and under HVF on an M3 or later
([meson.build](../../../meson.build)).

Stopping the machine is PSCI as well, where the devicetree has it: `SYSTEM_OFF` and
`SYSTEM_RESET`, in [machine/arm64/power.cpp](../../machine/arm64/power.cpp), reached
through `systemPower`. Their function identifiers are fixed by the specification rather
than named by the devicetree, which is the difference from `CPU_ON`. A Mac has no PSCI. Its
[watchdog](../../watchdog.md#the-hardware-watchdog) resets it, and the kernel cannot power
it off.

## Translation and interrupt ordering

TLB invalidation uses the required store, invalidation and completion barriers.
Inner-shareable TLBI operations reach other processors, so normal invalidation
needs no software shootdown IPI. User translations are tagged with an ASID, which
their invalidations name
([address space tags](../../memory/memory.md#address-space-tags)).
`abandonAddressSpace` still requires another processor to stop using a root before
its tables are freed.

Publishing a new valid kernel mapping includes `dsb ishst; isb` in `Pte::update`
to synchronize subsequent execution with table writes. User mappings receive a
context synchronization event on return to EL0. Do not remove these barriers based
only on emulator results.

`Irql` is kept in the control block, and the interrupt controller is told of a level only
once an interrupt arrives that it should keep out
([interrupt levels](../../interrupt-levels.md)). On the GIC, `priorityForIrql` maps a
level to `ICC_PMR_EL1`; raising protection lowers the numeric mask. Scheduler and
deferred-call interrupts both belong to dispatch level, so one arriving at dispatch
level or above is held in software until the level drops, and neither preempts a holder
of the scheduler's dispatch-level lock.

`PSTATE.I` and `PSTATE.F` are set and cleared together, and must be cleared during
initialization and synchronous exception handling: syscall and fault paths may
block and need scheduler interrupts. Hardware interrupt handlers retain their
exception-entry masking. Panic and idle paths also control the master mask.

Registers are mapped as Device-nGnRnE and the PCI windows the devicetree gives as
Device-nGnRE (`isPosted` in [`<arch/pte.h>`](include/arch/pte.h)), whichever asks for
uncached memory. Only the second lets a write be acknowledged before it reaches the device.
An Apple chip refuses a PCI write of the first kind, and a write of the second to its own
registers.

The trap frame saves FP/SIMD registers because kernel runtime code may use them;
`-mgeneral-regs-only` cannot be applied to the entire kernel runtime.

## Interrupt controllers

`InterruptController` in
[`<arch/interrupt_controller.h>`](include/arch/interrupt_controller.h) is what a
controller's driver provides, and [interrupt_controller.cpp](interrupt_controller.cpp)
holds what every controller shares: the interrupt numbers, each line's handlers and
their dispatch. The driver says how many lines it has when it installs itself, which
sizes the tables. Interrupts may arrive as IRQs or FIQs, and the controller need not have
a priority mask: one without keeps an interrupt out by masking IRQs or FIQs in the
interrupted code's `PSTATE`. The devicetree says which of the two drivers to start:
[gic.cpp](gic.cpp), for the GICv3 of QEMU's `virt`, where everything arrives as an IRQ, or
[aic.cpp](aic.cpp), for [Apple's](#apples-interrupt-controller).

Each CPU locates its redistributor by matching `GICR_TYPER` affinity to `MPIDR_EL1`.
It initializes its private interrupts, CPU interface and timer locally.

`MessageInterruptController` in the same header abstracts three PCI MSI paths:

- ITS: devicetree `msi-map` identifies the translation service. The kernel maintains
  its command queue, LPI property tables and per-requester translation tables, and
  gives every redistributor a pending table and a collection of its own while the
  boot processor sets the ITS up, before the others start. The message
  lines, which follow the controller's own, map to LPIs starting at 8192. Each LPI is
  mapped to the boot processor's collection and then moved (`MOVI`) to the collection of
  the processor the driver asked for.
- GICv2m: the frame advertises an SPI range; the device writes the allocated SPI
  number to `SETSPI_NS`. Requester identity is not used for translation. The
  distributor routes the SPI (`GICD_IROUTER`) to the processor the driver asked for.
- A Mac's ports: the host's `msi-ranges` gives a run of the AIC's lines, and each port takes
  what its devices write to `kPortMessageAddress`, the line's place in the run, and raises it
  ([port_messages.cpp](port_messages.cpp)). Requester identity is not used, and the processor
  the driver asked for is not kept.

The PCI helper receives an address/data pair and programs MSI-X or MSI without
controller-specific code in each driver. See [drivers/README.md](../../../drivers/README.md).

Each reports the page messages are written into (`messageInterruptDoorbell`). Behind the
virt board's SMMUv3 a message is translated like any other write, so the kernel maps that
page into every translated device's tables at its own address. A Mac's port takes a message
before its DART would translate it, and the page is one no translation gives out; see
[kernel/iommu.md](../../iommu.md).

### Apple's interrupt controller

An M1 Pro's AIC2 has the devices' wired lines alone. The timers and the interrupts
processors raise on each other belong to each processor and arrive as FIQs.

- **Numbers.** Kernel line 32 + *n* is the controller's line *n*, counting on from one die
  to the next, and 16 + *n* the devicetree's FIQ *n*, which is a timer. The software
  interrupts are the numbers below 16, as on a GIC.
- **Who takes a line.** The controller gives one to any processor whose IRQs are unmasked.
  It has no routing, so the processor a driver asks for is not kept, and no priorities.
  Reading its event register takes the next line and masks it, and the end of the service
  unmasks it, unless the kernel has masked it since.
- **Levels.** A level from `kDevice` up holds out every line by masking IRQs in the
  interrupted code's `PSTATE`. FIQs are never masked that way, since one bit would hold out
  the interrupts between processors along with the timers. What a level keeps out is held at
  its source instead: a timer is masked at the timer, and a software interrupt waits in
  `ProcessorControlBlock::softwareInterrupts`.
- **Between processors.** One hardware interrupt carries them all. The sender sets a bit in
  the receiver's word for which it is, then raises it through Apple's IPI registers.

## Thread-local storage

User-space TLS layout, descriptor resolution and thread storage lifetime are described
in [loader.md](../../../library/loader.md#thread-local-storage). The kernel saves and
restores `TPIDR_EL0` as part of each thread's context.

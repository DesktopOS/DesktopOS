# A translation per device

The kernel reports the IOMMUs it finds at boot and drives them, AMD-Vi or Intel's VT-d on the PC,
QEMU's SMMUv3 on the virt board and the DARTs of a Mac's PCIe ports, USB controllers, displays and
sound devices, so each device behind one reaches only memory allocated for it and, on the PC, raises only the
message interrupts created for it ([translation.cpp](iommu/translation.cpp), [amd_vi.cpp](machine/pc/amd_vi.cpp),
[vt_d.cpp](machine/pc/vt_d.cpp), [smmu_v3.cpp](machine/arm64/smmu_v3.cpp),
[dart.cpp](machine/arm64/dart.cpp)). The Device
Manager keeps an ended driver's memory until its device is reset, names the devices no IOMMU
confines, and logs which PCI functions can reach one another past the IOMMU. The
[device handle](../drivers/README.md#devices) is what the translation sits behind: drivers see only
device addresses, the kernel holds each PCI function's requester, and the memory a device reaches
comes from `deviceAllocate`. With a unit translating and remapping interrupts, DMA by a translated
device is part of the [threat model](../security.md#threat-model), within the limits
[below](#what-a-translation-does-not-cover). "The HP" here is the EliteBook 745 G6, with AMD-Vi, and
"the XPS" the Dell XPS 13 DX13260, with VT-d.

## The model

The unit of isolation is the requester, the PCI function an IOMMU identifies by bus, device and
function. Each requester a driver is bound to gets a translation of its own the first time the
Device Manager creates a device for it:

| Object | Lives | Holds |
|---|---|---|
| Translation (in the kernel, one per requester) | From the first `deviceCreate` naming the requester until the machine stops | The page tables the IOMMU walks for it, its device-address allocator and, on the PC, its interrupt remapping entries |
| Device (`deviceCreate`, one per offer) | Until its last handle closes | The memory allocated through it |
| Allocation (`deviceAllocate`) | Until `deviceUnmap` or the end of its Device | Its pages, entered in the translation at device addresses no other allocation for the requester uses |
| Another device's allocation (`deviceMap`) | The same | A reference to the other's pages, entered in this one's translation |
| Message interrupt (`interruptCreateMessage`) | Until its last handle closes | Its vector and, on the PC, a remapping entry of the translation's |

A device reaches the allocations of every Device made for its requester that still exists, and
nothing else. Usually that is one Device, the bound driver's; while a dead driver's memory is
[held](#when-a-driver-ends) it is two. A requester with no Device reaches nothing.

So the domain is per device rather than per driver process. One Xhci process drives both of a
laptop's xHCI controllers, and each controller reaches only what was allocated through its own
handle: neither needs the other's rings, and sharing a translation would let one controller's stray
writes reach the other's.

A pageset records the one device it was allocated for ([`Pageset::device_`](include/kernel/pageset.h)).
Another device can be given the same memory with `deviceMap`, as a Mac's display is what the GPU drew, and
then keeps a record of it in its own Device. Either may let go first, and the pages are freed once neither
has them and no handle does. It takes a handle that can read and write the pageset, so a driver can give its
device nothing it could not copy there itself, and only memory from `deviceAllocate`, whose pages stay
where they are.

Nothing else is mapped. A translated requester has no identity map and no bypass, and ATS, PRI and
PASID stay off: an AMD-Vi device table entry leaves IOTLB support clear, a VT-d context entry
translates untranslated requests alone, and an SMMUv3 stream table entry leaves EATS clear, so a
device cannot present an address as already translated. The one
exception is SMMUv3's: the interrupt controller's doorbell page is mapped for every translated
device ([Interrupts](#interrupts)). Ranges firmware says a device must reach at their own addresses
(IVMD entries in AMD's IVRS table, RMRR in Intel's DMAR) are not mapped; a unit in front of such a
device is left as firmware left it ([The kernel's part](#the-kernels-part)).

A platform device, one ACPI or the devicetree names rather than PCI, has no requester of its own.
The Device Manager passes where its registers are (`DeviceDescription::registers`), and the unit that
knows a device there answers with the requester the kernel gave it, in PCI segment `kDeviceSegment`,
which no PCI host has (`Unit::requesterAt`). A Mac's USB controllers, the coprocessors of its
[displays](#a-device-that-is-running), its sound ports and the processor its microphones are behind are
the ones it does this for, from the `iommus` properties of their nodes, or of the DMA controller that
moves their samples. The HP's IVRS names a platform device too, an SD host controller
no driver serves ([The HP](#what-the-hps-firmware-describes)); the XPS and the virt board have none.

### Device addresses

A translated device's addresses are allocated per translation from the ranges the memory map gives
as RAM, lowest first, above the first megabyte (`Unit::deviceAddresses` in
[iommu.h](include/kernel/iommu.h)). These rules do four things:

- **A device address never names device registers.** Without ACS on the path, a switch routes a
  write inside a peer's BAR straight to the peer without passing the IOMMU, and the PC's units take
  writes to 0xFEE00000–0xFEEFFFFF as interrupts whatever the page tables say. RAM ranges contain
  neither, on either architecture, without the kernel knowing the PCI host windows, which on the PC
  only the ACPI service learns.
- **`addressLimit` bounds the device address, not the page.** Addresses come out below 4 GB on any
  machine with a few gigabytes of RAM there, and the pages behind them can come from anywhere, so
  the Device Manager's DMA pools stop needing low memory.
- **`kDeviceContiguous` is a run of device addresses, not of memory.** A pool or a GPU buffer no
  longer needs a physically contiguous block, and `kOutOfBounds` for a run larger than the
  allocator's largest block applies only to untranslated devices. A run is aligned as an allocator
  block of its size would be, up to the largest block's 4 MB, so drivers see the same alignment
  either way.
- **Other memory is one run too,** starting at a multiple of 2 MB if it is at least that long, and
  of 64 KB if it is at least that. Its pages come from the largest blocks free, so a GPU can map it
  with pages of those sizes, and so can the unit wherever 2 MB of it is one block.

Physical pages are taken highest region first ([memory.md](memory/memory.md#physical-memory-layout))
and device addresses lowest first, so a device address is rarely its page's physical address. An
engine that bypasses the IOMMU, or a driver that assumes a physical address, then fails visibly
rather than working by coincidence.

A unit that cannot translate RAM's addresses gives others, and leaves out what a write to one would
reach in place of memory. An SMMUv3 here translates 39 bits and a DART 32, so where RAM starts above
that, as at a Mac's 1 TB, its ranges are all of those but the PCI host's windows, which the
devicetree gives, and the doorbell's page.

A unit's pages can be larger than the processor's (`Unit::pageSize`), as the 16 KB of an Apple
chip's are. `deviceAllocate` then takes memory in aligned runs of that size and rounds the
allocation up to whole ones, so that a translation never reaches a page of something else. Drivers
need no change, since their transfers go through memory allocated this way.

An untranslated device, one that no IOMMU the kernel drives sits in front of, keeps today's
behavior: its addresses are physical, a contiguous run is contiguous memory, and nothing limits what
it reaches.

### A device that is running

The boot loader leaves a Mac's built-in display lit, with its coprocessor running and the two DARTs in
front of them translating. Those DARTs are locked: where a stream's tables are cannot be changed until the
machine restarts. The HDMI port's coprocessor runs too, behind two DARTs of its own. So the kernel keeps
the tables of both as they are and adds to them ([dart.cpp](machine/arm64/dart.cpp)):

- **Three streams are one device:** the coprocessor's own, its DMA's and the display's. Each has tables of
  its own, and an allocation is entered in all three at the same address, since what the driver is given
  to show is written by one and read by another.
- **Its device addresses** are those where no stream had anything, in steps of the 32 MB a lower table
  covers. No lower table of the boot loader's is ever written.
- **The display's registers,** which the coprocessor drives itself, and the one it says its need of
  memory's bandwidth in, are mapped for its own stream at the low 32 bits of their physical addresses,
  which is where its driver tells it they are. They are the ones its devicetree node names.

If any of it is not as the kernel expects, such as a stream that does not translate, the kernel leaves
those DARTs alone, and the coprocessor's driver then fails to start it.

### Mapping and unmapping

`deviceAllocate` enters the pages before it returns. A new entry needs no invalidation on SMMUv3; on
AMD-Vi and VT-d it does when the unit reports that it caches entries that are not present (NpCache,
Caching Mode), which QEMU's AMD-Vi model does, and its VT-d model and the units of the HP and the
XPS do not.

`deviceUnmap`, and the end of a Device that still has memory, remove the entries, invalidate the
unit's caches for them, wait for the unit to confirm (AMD-Vi's COMPLETION_WAIT, VT-d's invalidation
wait, SMMUv3's CMD_SYNC), and only then release the pages. Every unmap waits. Linux batches
invalidations because it maps and unmaps for each transfer; here a translation changes when a driver
binds, opens a connection or creates a GPU buffer, and transfers copy through memory that stays
mapped ([Block buffers](../drivers/README.md#block-buffers)), so the wait is rare.

For a translated device this enforces `deviceUnmap`'s contract instead of trusting it: a driver that
unmaps memory its device is still writing gets faults, not writes into pages the allocator has
since handed out.

## When a driver ends

The Device Manager keeps a dead driver's Device until the device is known to have been reset
([When a driver ends](../drivers/README.md#when-a-driver-ends)), and with a translation that is
what holds the driver's memory: its allocations stay mapped beside the next binding's, at device
addresses the next binding is never given, so a device still working through rings from before
writes into memory no one else has. A reset is known when the next driver's `DriverProvider.bind`
replies `reset: true`, or when the device's bus woke it from a power state with a reset and
`wakeChild` replied so. A function-level reset, which PciBus does not issue, would count too. A
device no driver resets, among them the GPU, since AmdGpu does not reset it on bind, keeps the
memory until the machine restarts.

The kernel needs nothing for this, and blocking the device instead would be enough for memory:
once the entries are gone and the unit has confirmed, the pages can be freed whatever the device
does. Holding is for the device's sake. A device whose DMA starts failing mid-transfer may wedge or
raise a fatal error until it is reset, and holding costs only memory that was already allocated, no
more than the driver had. The alternative considered, a kernel call through which a new binding
retires older ones, would still need to learn when a device was reset, which only its driver or bus
can tell, and an untranslated device would still need the manager to keep its Device.

A declined offer's Device closes at once, as now, since a declining driver has not started the
device. If one had, the device now faults rather than writing freed memory.

## Interrupts

Confining memory is not enough on the PC. A message interrupt is a write to 0xFEExxxxx, which its
units do not translate through page tables, so without remapping a confined device could still send
any vector to any processor, and NMI, INIT and SMI messages besides. Interrupt remapping is part of
the guarantee, not an addition to it.

- **AMD-Vi.** Each translation has an interrupt remapping table. `interruptCreateMessage` on a
  translated device takes an entry in its requester's table, fills in the vector and processor the
  interrupt would otherwise have named, and returns 0xFEE00000 and the entry's index as the address
  and data, so a device raises only interrupts its table holds. When the interrupt's last handle
  closes, its entry is removed, and the unit confirms, before its vector can go to another device.
  An entry keeps its processor for as long as it exists; the kernel moves no interrupt. A driver's
  device lets no INIT, NMI, ExtInt, LINT or system management message through, whatever
  IVRS says. A requester with no Device has its fixed and arbitrated interrupts aborted, and its
  other messages pass as IVRS's settings say, as Linux leaves them.
- **VT-d.** A unit has one table for every requester behind it, and each entry names the requester
  that may raise it, all sixteen bits of which must match. `interruptCreateMessage` takes a free
  entry, and returns a message in the remappable format naming its index, with data of zero. A
  message in the format a processor takes, or naming an entry that is empty or another requester's,
  is refused and reported as a fault. Interrupts are remapped only if DMAR's flags say the platform
  can and it names a unit for each I/O APIC in the MADT; the unit's own fault interrupt is never
  remapped.
- **The I/O APICs behind VT-d** go through their unit's table as well, since the unit refuses their
  messages like any other's. Setting up a wired line gives it an entry, with the I/O APIC's
  requester from DMAR, the line's vector and the boot processor, and the redirection entry holds the
  entry's index (`IoApicRemapper` in [apic.h](arch/x86_64/include/arch/apic.h)). Both say whether
  the line is level triggered and both hold the vector, since the end of a level-triggered interrupt
  reaches the I/O APIC as its vector. A device could raise wired lines' vectors if it had the I/O
  APIC's requester, so `deviceCreate` refuses that with `kAccessDenied`.
- **What the kernel keeps on AMD-Vi.** Interrupts pass unremapped from the kernel's own sources: the
  I/O APICs and HPET, which appear in IVRS as special devices with requesters of their own and which
  the kernel programs in the format a processor takes, and the unit's own function, which raises
  its event interrupt. Their entries leave the interrupt settings invalid, which passes every
  message as it is. Where the unit covers those
  requesters, `deviceCreate` refuses them with `kAccessDenied`. On the HP they are 00:14.0, the
  FCH's SMBus function, which the FCH's I/O APIC and the HPET present, and 00:00.1, where there is
  no function, for the other I/O APIC; the unit's own function, 00:00.2, is outside what it covers.
  Sharing the I/O APIC's requester, the SMBus function could raise any interrupt, and no driver is
  given it.
- **SMMUv3.** A message is a write the SMMU translates like any other, so the doorbell's page is
  mapped into each translated device's tables at its own address, which lies outside every RAM
  range. Behind a GICv3 ITS that also isolates: the ITS takes the writer's device ID from the bus,
  so a device raises only events its own table holds. Behind a GICv2m frame, the only message
  controller HVF offers ([aarch64 notes](arch/aarch64/README.md)), any device that can write the
  frame can raise any of its lines. A forged one wakes another driver, which finds no work, as
  drivers already allow for, or floods it. Interrupt isolation under QEMU therefore needs TCG with
  `msi=its`.
- **DART.** A Mac's PCIe port takes a write to the doorbell's address before the DART sees it, and
  raises the line whose number was written. Any device behind a port can raise any of the lines set
  aside for messages, as behind a GICv2m frame.

## Faults

AMD-Vi records faults in its event log, SMMUv3 in its event queue, and VT-d and a DART in registers
of their own, each with an interrupt. The kernel logs a fault with the requester and, for a
translation fault, the device address and whether the device read or wrote, as in `SMMUv3: an access
to an unmapped address by pci00:0c.0, writing device address 7ffffff000.`, and counts it against the
requester. AMD-Vi logs an interrupt it refused as `AMD-Vi: an interrupt its entries do not allow,
from pci00:04.0, at`, then the address its event gives, and counts it the same way. QEMU 11.1.2's
AMD-Vi model writes its events with the address zero and every page fault marked as an interrupt's,
so there every fault reads as an interrupt refused at 0; its count is right. It writes no event for
an interrupt it refuses, so there those are neither logged nor counted. VT-d's lines give the
hardware's reason code as well, as in `VT-d: an access to an unmapped address by pci00:10.0, writing
device address 7ffffff000 (reason 05).`, and for an interrupt the entry it named. `objectInfo` on
any Device made for the requester reports the count (`DeviceInfo.faults` in
[device.h](../common-include/base/system/device.h)). Logging is limited to eight lines a second for
each unit, with a line saying how many were not shown, since a device looping on a bad address
faults at bus speed. A VT-d unit may have a single register for faults, and an interrupt for each,
so the unit is told to report no more of a requester that faults a thousand times in a second, by
its context entry, until the machine restarts or, for one no device was created for, until one is.
No entry says that for interrupts, so there the unit's fault interrupt is masked instead. A fault's
line does not name the driver; the Device Manager's log says which driver took the requester. Still
to come: the count in the [Stats service](../services/stats.md), and whether the Device Manager,
told through a signal on the Device, should end the driver. The access is blocked either way.

## The kernel's part

The IOMMU drivers belong in the kernel, since they are the boundary: a user-space driver for the
IOMMU would hold every page. A generic part, [iommu.h](include/kernel/iommu.h) and
[translation.cpp](iommu/translation.cpp), keeps the translations by requester and their address
allocators, and reaches each kind of unit through two interfaces: a `Unit`, which says which
requesters it covers and makes a requester's tables, and its `Tables`, which enter and remove pages
and wait for the unit. A `Unit` also says which requester it sees in place of another (AMD-Vi's
aliases), and those share a translation. A Device holds its requester's translation, and
`deviceAllocate` and `deviceUnmap` go through it ([device.cpp](object/device.cpp)). AMD-Vi and VT-d
live beside the PC machine code, SMMUv3 and DART beside the ARM machines'. `iommu=0` on the boot
command line leaves every unit but a DART as firmware left it, and `iommugpu=0` a VT-d unit with
only display controllers behind it, with the report saying so.

Discovery prints what it finds at boot in every build:

- **AMD-Vi.** IVRS is walked as the MADT and FADT are
  ([firmware_tables.h](machine/pc/include/machine/firmware_tables.h)). For each unit the kernel
  takes the highest IVHD type it understands, which gives the unit's registers, segment and
  requesters, including aliases (a requester the unit sees in place of another, as for a function
  behind a PCI-to-PCI bridge), special devices and ACPI devices. IVMD entries give the unity ranges.
  The kernel reaches the unit's own PCI function through ECAM, found in MCFG, where it reads the
  capability header and programs the event interrupt.
- **VT-d.** DMAR gives each unit's registers and segment, the functions, bridges, I/O APICs and
  HPETs behind it, each as a path of bridges from a bus, and one unit for every function no other
  names. A bridge stands for everything below it, by the buses firmware gave it. RMRR structures
  give the memory some devices must reach at its own address, and SATC the devices with an address
  translation cache, which the report names.
- **The virt board.** The devicetree's `arm,smmu-v3` node, and the PCIe node's `iommu-map`, which
  maps a requester to a stream ID, with `msi-map` beside it for the ITS. QEMU puts the SMMU only in
  front of the PCIe root complex, so the virtio-mmio transports stay untranslated. The kernel drives
  only a unit that is coherent (`dma-coherent`, and IDR0 says so), since it writes tables and queues
  through the direct map; one that is not is left as firmware left it, with a line saying why.
- **A Mac.** The `apple,t6000-dart` nodes the PCIe node's `iommu-map` names, one in front of each
  port, those the `iommus` of each USB controller names, two to a controller, and those of the
  built-in display's coprocessor, its `piodma` child and the display at the same DART. Those of the DMA
  controller the sound ports' node names in `dmas`, two that translate alike, and the one the always-on
  processor and the microphones' DMA controller share are taken too. The DARTs of the chip's other
  devices are not.

Each unit's report says whether firmware left it translating (`AMD-Vi:   off at the hand-off` or
`translating at the hand-off`, and the same for `VT-d:` and `SMMUv3:`).

Enabling. Translation starts once the memory manager is up and before the first user process, with
every requester blocked: an AMD-Vi entry valid, translating through an empty table, permitting
neither reads nor writes and aborting fixed and arbitrated interrupts, for every requester the
device table holds but [those the kernel keeps](#interrupts); a VT-d root table and an SMMUv3 stream
table with no valid entry, so that the unit refuses the requester's accesses and records them. The
kernel does no DMA of its own, so nothing it needs stops. A device firmware left mastering, such as
an xHCI controller under the firmware's legacy USB support, faults until its driver resets it.
Firmware that left the IOMMU enabled at the hand-off is disabled and programmed afresh, except the
DARTs of [a display that is running](#a-device-that-is-running). The kernel
also takes down VT-d's protected memory regions, firmware's barrier from before translation starts,
once its unit translates. An AMD-Vi unit whose IVRS has IVMD entries, or a VT-d unit in front of a
device an RMRR names, is left as firmware left it, with a line saying so. On the PC this happens in
`amdvi::start` and `vtd::start`, once the processors are started; on the virt board in
`startIommus`, after message interrupts are set up, since each translated device's tables map their
doorbell.

Structures:

- **AMD-Vi.** A device table sized to the highest requester IVRS describes (32 bytes an entry, 2 MB
  for a whole segment), with IVHD's INIT, NMI, ExtInt, LINT and system management settings in each
  blocking entry as Linux puts them; a page-sized command buffer, each batch ending in a
  COMPLETION_WAIT whose store the kernel waits for; a page-sized event log drained by a DPC on a
  message interrupt the unit's PCI function raises; and for each translation a domain ID,
  three-level tables for 39-bit device addresses, whose pages force coherence, and an interrupt
  remapping table. That table has 32 entries in the 32-bit format, one for each message line of the
  PC's interrupt controller, since no requester can hold more, and 8-bit APIC IDs, which is all the
  kernel's messages name. It has a page to itself, since QEMU's model reads an entry past the
  table's end if a message's data names one, and an empty page aborts those too. A unit is refused
  if memory extends past 39 bits. The kernel tells the unit every entry changed, one
  INVALIDATE_DEVTAB_ENTRY each, whenever it turns it on, and has it forget a remapping table, one
  INVALIDATE_INTERRUPT_TABLE for each requester pointing at it, whenever an entry is entered or
  removed, waiting for the unit each time.
- **VT-d.** Legacy mode: a root table, a context table for each bus in use, made when the bus's
  first requester is, and for each translation a domain ID and four-level tables, or three-level
  ones where the unit has no others, with 2 MB pages where the unit takes them and the memory
  allows, and snooping forced where the unit can. The interrupt remapping table is a page of 256
  entries, more than there are message lines and wired lines together, with x2APIC destinations
  where the processors run in that mode and the unit has them. Invalidations go through a page-sized
  queue, of 256-bit descriptors if the unit offers scalable mode and 128-bit ones if not, each batch
  ending in a wait whose store the kernel waits for. A unit that is not coherent does not look in
  the processors' caches when it reads a table, so every store to one is written back to memory
  before the unit can need it (`Unit::publish`). A device DMAR says needs its address translation
  cache has the hardware use it unasked in legacy mode, which is what Linux relies on, and the wait
  covers the cache's invalidation. A unit is refused if it has no invalidation queue, needs its
  write buffer flushed, or translates fewer bits than memory takes. All units share one message
  interrupt and DPC for faults.
- **SMMUv3.** A two-level stream table with a 16 KB second level for each bus in use, made when the
  bus's first requester is, stage 1 with one context descriptor per stream, an ASID per
  translation, and three-level tables in the VMSAv8-64 format the kernel's own aarch64 tables use,
  whose entries are built with the same `Pte`, with a 4 KB granule, or a 16 KB one where the unit
  has no other the kernel can use. A page-sized command queue, each
  batch ending in a CMD_SYNC the kernel waits to see consumed, and a page-sized event queue drained
  by a DPC on the unit's wired event and global error interrupts.
- **DART.** For each stream one of the four tables it can have, two levels of 16 KB pages, which
  cover the unit's 32 bits, and a register that turns translating on. The functions of one device
  are one stream, so they share a translation, as the host's `iommu-map-mask` says. A unit has power
  only once the driver of the PCIe host has turned the host on, so the kernel touches its registers
  first when a Device is made for a requester behind it, and turns every stream off then. A USB
  controller's has power once the driver of its port has turned that on, which is after a Device was
  made for the port, so its registers are first touched when memory is allocated for the controller.
  The controller's two DARTs walk the same tables. The last error is kept in registers, which a DPC on
  the unit's interrupt reports.

A last-level table maps 2 MB in a 4 KB page, so tables come to about 0.2% of what they map. They are
not charged; the memory they map is charged as `deviceAllocate`'s already is.

Out of user space's reach:

- **The units' registers.** `pagesetCreatePhysical` refuses them, as it refuses RAM the kernel uses.
  Otherwise any holder of `physical-memory`, among them the ACPI service running firmware's
  bytecode, could turn translation off. The Devicetree service also leaves out the SMMU's node, so
  the Device Manager never offers it, or its interrupts, to a driver.
- **The unit's PCI function.** Its configuration space holds AMD-Vi's base address. PciBus can
  write it and must leave it alone; it is trusted with that as it is with the requesters it
  publishes.

Suspending. The units lose their registers in S3, and their tables, in RAM, survive. The kernel
restores the registers and the fault interrupt, and invalidates everything, before
devices resume, right before the I/O APICs in [suspend.md](suspend.md#waking) (`iommu::resume`).
That order matters for interrupts: a message remapped by AMD-Vi has an entry's index, below 32, as
its data, which a unit that is off would deliver as that vector, one of the processor's exceptions,
and an I/O APIC's redirection entry in VT-d's format means something else to a unit that is off.
Suspending to idle leaves the units on.
Only the PC suspends; the virt board's SMMUv3 keeps its state for as long as the machine runs.

## Interface

- `deviceCreate` resolves the requester to a unit, or to none, making its translation the first
  time, and refuses with `kAccessDenied` a requester the kernel [keeps](#interrupts).
- `deviceAllocate` reports device addresses, which `addressLimit` bounds; for a translated device
  the pages are anywhere.
- `deviceUnmap` waits for the unit before returning.
- `interruptCreateMessage` on a device whose interrupts are remapped returns the address and data
  of an entry in its requester's table.
- `objectInfo` on a Device reports its requester, whether it is translated (`kDeviceTranslated`),
  and its requester's faults.
- libvirtio accepts `VIRTIO_F_ACCESS_PLATFORM` whenever a device offers it, as QEMU's virtio-pci
  devices do with `iommu_platform=on` and need before their DMA goes through the IOMMU
  ([transport.h](../user-include/virtio/transport.h)). Such a device is modern-only, so the
  virtio-block and virtio-entropy manifests match the modern PCI IDs too.
- `DriverProvider.bind` and `DeviceProvider.wakeChild` reply `reset`
  ([device.capnp](../services/devicemanager/device.capnp)).
- The Device Manager names the bound devices no IOMMU confines in one line, as it names those it
  powered down ([Devices](../drivers/README.md#devices)).
- `iommu=0` and `iommugpu=0` on the boot command line
  ([commandline.md](../library/commandline.md)).

## What a translation does not cover

- **Untranslated devices.** The virtio-mmio transports on the virt board, every device on a virt
  board run without `--iommu`, and every device on a machine whose IOMMU the kernel does not drive:
  a PC whose IVRS or DMAR the kernel refuses or that has neither, any machine booted with `iommu=0`,
  and the GPU of one with VT-d booted with `iommugpu=0`. The Device Manager names those bound at
  boot.
- **Interrupts on the virt board under HVF**, whose GICv2m frame any translated device can write
  ([Interrupts](#interrupts)), and from the requesters the kernel keeps on AMD-Vi, among them the
  HP's SMBus function.
- **Peers.** A driver can give its device any address, a peer's BAR included, and where nothing on
  the path implements ACS that write can reach the peer without passing the IOMMU. Functions that
  can reach one another this way form an isolation group, which only PciBus, reading configuration
  space, can work out. It puts ACS in force where functions offer it, publishes each function's
  group, and the Device Manager logs the groups of more than one
  ([Enumeration](../drivers/README.md#enumeration-and-matching)). On the HP the largest is seven
  functions of the GPU's device ([below](#what-the-hps-firmware-describes)).
- **The GPU's carve-out.** The integrated GPU reaches its firmware-reserved memory by its own path,
  not through the IOMMU, and AmdGpu holds `physical-memory` to map it, which lets it map, from the
  processor, any hole in the memory map, ACPI tables among them, though not RAM the kernel uses or
  the firmware's [runtime services](boot.md#runtime-services), which the kernel calls. IntelGpu
  holds the right for the same reason, and the XPS's display reads stolen memory the same way.
- **Units with a device firmware reserved memory for**, by IVMD or RMRR, which the kernel leaves as
  firmware left them, so every device behind them is untranslated. Neither the HP nor the XPS has
  any.
- **A GPU's address translation cache.** Where firmware says a device needs its own, as the XPS's
  does of the GPU and NPU, the hardware trusts the translations the device keeps, so a device that
  is itself malicious, rather than its driver, could use one it made up.
- **A Mac's GPU.** It has an MMU of its own and no DART in front of that, and its driver keeps the page
  tables. The driver can therefore have the GPU read and write any memory. The kernel keeps to dropping
  what the GPU has cached of them (`deviceInvalidate`), which takes an instruction only it may use. The
  address space and range it is given are the GPU's, so a driver can cost the processors their own
  translations of the same number, and no more.
- **What a Mac's display had.** Its coprocessor keeps what the boot loader entered for it, which is its own
  firmware's memory and the boot loader's screen, and reaches the display's registers.
- **Before translation starts:** the firmware and the boot loader.
- **What a device writes into its own memory.** A confined device can still hand its driver
  malformed rings and completions. For the threat model to include a device's firmware, and not
  only its driver, each driver has to treat what its device writes as untrusted input, checking
  indices, lengths and identifiers before using them. That is a review per driver, starting with
  Wi-Fi, Ethernet and USB, whose devices parse what arrives from outside. Until then a device that
  takes over its driver gains the driver's authority, though still no other memory.
- **Denial of service.** A device can stall, flood interrupts, or fail its own transfers.

## The threat model

With a unit translating and remapping interrupts, [security.md](../security.md#threat-model)
counts DMA by a translated device as in scope. A driver compromised through its input, or device
firmware compromised through its own (the Wi-Fi card's firmware parses frames from the air), reaches
only its device's memory and raises only its device's interrupts: not the kernel's memory, other
processes', or other devices'. A [GPU](../security.md#gpu) client that escaped its context's address
space would be confined to the GPU's translation, which holds other clients' buffers but nothing
outside the GPU. The limits [above](#what-a-translation-does-not-cover) are listed there with it.

## What the HP's firmware describes

From Linux 7.2 on the HP EliteBook 745 G6 with BIOS R74 01.33.00, collected by
[capture-iommu-linux.sh](../tools/capture-iommu-linux.sh) on 2026-11-09, with IVRS decoded by the
kernel's own parser as well as `iasl`:

- **One unit**, 00:00.2 in segment 0, with 512 KB of registers at 0xFC000000. IVRS is published
  with the BIOS settings the machine had then, and describes the unit three times, as IVHD types
  10h, 11h and 40h, whose entries agree apart from 40h's ACPI device.
- **Requesters** 00:01.0 to ff:1f.6, and bus 0xff aliased to 00:14.4. The root complex, 00:00.0, is
  outside both, as is the unit itself.
- **Special devices.** The FCH's I/O APIC (ID 33) and the HPET present 00:14.0, the SMBus function,
  and the root complex's I/O APIC (ID 34) presents 00:00.1, where there is no function. Only the
  FCH I/O APIC's settings pass INIT, ExtInt, NMI, LINT0, LINT1 and system management messages.
- **One ACPI device,** PNP0D40, an SD host controller, as 00:13.1, where there is no PCI function.
  No driver serves it.
- **No IVMD**, so no unity or exclusion ranges.
- **The unit** reports IOTLB support and no NpCache in its capability header (190b640f), and no
  x2APIC destinations for remapped interrupts in its extended features (004f77ef22294ada, XTSup
  clear), which its eight processors, with APIC IDs below 16, do not need. MCFG maps buses
  0 to 63 at 0xF8000000.
- **Reserved addresses.** Linux keeps 0xFD00000000–0xFFFFFFFFFF, AMD's HyperTransport range, out of
  every domain, besides the interrupt window. Device addresses taken from RAM ranges avoid both.
- **Isolation groups**, as Linux forms them from ACS: the GPU alone, its ACS capability having
  nothing to control; the other seven functions of its device (HDMI audio, PSP, both xHCI
  controllers, ACP, HDA and the MP2) together; the RTL8168's five functions together; 00:14.0 and
  00:14.3 together; the eight functions of 00:18 together; and the Wi-Fi card and the NVMe drive
  each alone behind a root port with ACS. PciBus forms the same groups from those registers, as
  lspci decoded them ([groups_test.cpp](../drivers/pcibus/groups_test.cpp)).
- **The GPU under Linux** is in an identity domain. Linux's AMD-Vi driver gives one to every device
  that supports PASID unless memory encryption or SEV-SNP is on, so Linux says nothing about whether
  the GPU's engines work translated.
- **Off at the hand-off.** Firmware leaves the unit off, by the kernel's own report on the same BIOS
  on 2026-11-09, so there is nothing to undo before programming it.

## What the XPS's firmware describes

From Linux on the XPS 13 DX13260, captured on 2026-11-29, with DMAR decoded as the kernel does
(`dmarSelfTest` in [firmware_tables_test.cpp](machine/pc/firmware_tables_test.cpp) has the table):

- **Three units**, version 7.1, for 42-bit addresses in segment 0, with flags saying that interrupts
  can be remapped and that the system should keep devices from memory while it starts. The one at
  0xFC800000 has the GPU, 00:02.0, to itself; the one at 0xFC810000 the processor's thermal
  function, 00:04.0, its telemetry, 00:0a.0, and the NPU, 00:0b.0; and the one at 0xFC820000
  everything else.
- **The I/O APIC** (ID 2) presents 00:1e.7 and the HPET 00:1e.6, both behind the last unit.
- **No RMRR**, so no memory a device must reach at its own address.
- **SATC** says the GPU and the NPU need their address translation caches.
- **The units** offer four-level tables alone, 256 domains, 2 MB and 1 GB pages, x2APIC destinations
  and scalable mode, and have one fault register each. None is coherent: a table's stores have to be
  written back. Only the last can force snooping.
- **Off at the hand-off.** Firmware leaves all three off, with the root table it gave them still
  set.
- **Linux** on that capture remapped interrupts and left DMA untranslated, its distribution's
  default.

## Testing

- **The units under QEMU.** `tools/run.py --iommu` gives the machine its unit: `iommu=smmuv3` on the
  virt board, and `-device amd-iommu,intremap=on,dma-remap=on`, placed before every PCI device, on
  q35, or `-device intel-iommu,intremap=on` there with `--iommu intel`. It also gives the virtio-pci
  devices `iommu_platform=on,disable-legacy=on`, without which QEMU's virtio devices reach memory at
  physical addresses whatever the IOMMU says, and a test run gets the test device described below.
  While nothing translates, QEMU lets every access through: an SMMUv3 that is off bypasses unless
  GBPA says to abort, and an AMD-Vi unit with no device table passes interrupts through unremapped.
- **SMMUv3 under QEMU.** On the virt board `--iommu` also moves the virtio devices to virtio-pci
  with `iommu_platform=on,disable-legacy=on`, so the virtio drivers run translated. The entropy
  device stays on virtio-mmio, keeping that transport and the untranslated path covered. The xHCI
  controllers, and the hardware set's AHCI and NVMe, are on PCIe already. `tools/run.py test aarch64
  --headless --iommu` passes the whole suite under HVF with every PCI device translated
  (2026-11-10, QEMU 11.1.2), with no fault logged but the test device's. HVF keeps GICv2m, so
  covering interrupt isolation takes a TCG run with `msi=its`. `--iommu` stays opt-in:
  it is measurably slower in one workload (below), and it cannot be combined with `--graphics
  vulkan`, whose UTM machine has neither the test device nor message interrupts for virtio-pci.
  With `--mac` as well, the unit has 16 KB pages alone and RAM is out of its reach
  ([the Mac model](../tools/macmodel/README.md)).
- **DART on the Mac model.** `tools/run.py test aarch64 --headless --mac --iommu dart --tests
  iommu,iommuHeldMemory` puts a device of the model's behind a DART and a PCIe port it models too. It
  makes the same checks as the test device described below, and that a message interrupt arrives after
  each transfer. With `--hardware` the model has the built-in display's DARTs, locked and translating, and
  stops the run if the kernel changes what it found there or the display is sent where it does not reach.
- **AMD-Vi under QEMU.** QEMU 11.1.2's `amd-iommu` builds an IVRS for its unit, which the kernel
  finds: one IVHD of type 11h with an entry for each function and the I/O APIC as 00:14.0, and no
  HPET, alias or ACPI device, so the HP's table is the one that exercises those. Its model
  translates for QEMU's own devices only with `dma-remap=on`, and for a requester only once told its
  entry changed; it lets an entry with no levels (mode 0) through whatever the entry permits, which
  is why a blocking entry translates through an empty table instead. Under KVM it remaps interrupts
  only with `kernel-irqchip=split`, which `tools/run.py` adds. `tools/run.py test x86_64 --headless
  --iommu` passes the whole suite with every PCI device translated and its interrupts remapped,
  through its suspends, with no fault logged but the test device's, under TCG (2026-11-10, QEMU
  11.1.2) and under KVM (2026-12-17, QEMU 11.0.3). QEMU resets its devices when the machine wakes,
  so the disks working afterwards shows the unit was programmed again. That the drivers' interrupts
  arrive at all shows the remapping: each device writes an entry's index, below 32, as its data,
  which unremapped would name one of the processor's exception vectors. Nothing there checks that a
  device's message is refused once its entry is gone, or that a requester with no Device has its
  interrupts aborted.
- **VT-d under QEMU.** QEMU 11.0.3's `intel-iommu` builds a DMAR with one unit for everything,
  naming the I/O APIC as ff:00.0. Like the XPS's units it is not coherent, though a table store not
  written back goes unnoticed there, and unlike them it has 48-bit addresses and offers no scalable
  mode unless asked (`x-scalable-mode=on`). `tools/run.py test x86_64 --headless --iommu intel`
  passes the whole suite under KVM with every PCI device translated and every interrupt remapped,
  the wired lines' through the I/O APIC included, through its suspends, with no fault logged but the
  test device's (2026-12-31).
- **The parser against the HP's table.** The kernel's IVRS parser and report, compiled for the
  host with the HP's IVRS, MCFG and the unit's configuration space from the Linux capture in
  place of firmware memory, print what `iasl` decodes. That check is not in the tree; the HP's
  boot report is the lasting one.
- **A device that must fail.** QEMU 11.1.2's `iommu-testdev` is a PCI function that writes a pattern
  to a device address its registers name and reports whether the write was refused. A test run with
  `--iommu` adds one on either board, and [drivers/iommutest](../drivers/iommutest/iommutest.cpp),
  in the test media only, checks for the suite's `IOMMU` test that writes to a page, and to the last
  page of a contiguous run and of 2 MB, allocated for the device land there, that the 2 MB is one
  run aligned to its size, and that a write where nothing was allocated is refused and counted
  against the device, as one to memory just unmapped is refused. The device
  reads the pattern back from a physical address, which the driver does not know, so whether a write
  landed is read from the memory instead. It cannot test interrupt remapping: it writes only a fixed
  pattern, and QEMU's model takes its writes to the interrupt window as coming from 00:00.0, since
  it sends them without its requester.
- **Held memory.** The suite's `IOMMU held memory` ends the test device's driver with the device
  given a page of its memory, and checks the device's write there lands, with no fault, after a
  bind that did not reset it, and is refused after a later one that did.
- **The HP** runs with its unit translating every PCI device, the GPU included, and remapping
  their interrupts, with no fault logged (2026-12-30).
- **The XPS** runs with its three units translating every device bound and remapping their
  interrupts (2026-12-31). The display and all six of the GPU's engines work through its unit, 2 MB
  pages and compression included, in the checks IntelGpu makes as it starts
  ([On the laptop](../drivers/intelgpu/README.md#on-the-laptop)). One fault is logged at boot: the
  xHCI controller at 00:14.0 reads an address firmware had given it, between its driver letting it
  master the bus and resetting it.
- **Cost under HVF.** On 2026-11-09, on an M4 Mac mini under HVF with QEMU 11.1.2, comparing
  `tools/run.py test aarch64 --headless --fresh` with and without `--iommu`:
  - The whole suite took 104.3 s without and 104.3 and 104.5 s with, over two runs each.
  - `--tests measureWrites --command-line measure=writes` wrote back 32 MB written in 4 KB,
    64 KB and 1 MB writes, through virtio-blk on close, in 60–62, 86–88 and 51–52 ms without, and
    61–65, 86–87 and 51–52 ms with, over two runs each. (On the 1 MB pass the benchmark runs out
    of room on the data volume and writes 29 MB.)
  - `--tests measureComposition --command-line measure=composition` gave medians within 3% of each
    other for every workload but one, over four runs each: presenting a moving overlay took a
    median 1.25 ms without and 1.32 ms with, and every run with was slower than every run without.

  Under TCG nothing has been measured. On hardware the cost is IOTLB misses, which tables that
  rarely change keep few.

## Open questions

- **Does every engine of the Picasso GPU reach system memory through AMD-Vi?** AmdGpu puts device
  addresses in the GART and the GPU's page tables, and an engine that bypassed the IOMMU would read
  the wrong pages, since device addresses differ from physical ones. The desktop drawing on the
  HP with the GPU translated shows the PSP's firmware loads, the graphics engine and the display
  engine work through it; the others have not been watched. Linux leaves the GPU untranslated, so it
  cannot answer this unless memory encryption is on: with SME active (`mem_encrypt=on`, where the
  firmware enables it) Linux translates the GPU like any other device.
- **Should a device that faults have its driver ended?**

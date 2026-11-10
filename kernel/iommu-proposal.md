# A translation per device (proposal)

This is a proposal; nothing in it is built. The kernel drives no IOMMU on either architecture, so a
driver can program its device to read or write any physical address, and DMA is outside the
[threat model](../security.md#threat-model). The [device handle](../drivers/README.md#devices) was
shaped for this: drivers see only device addresses, the kernel holds each PCI function's requester,
and the memory a device reaches comes from `deviceAllocate`. What follows puts a translation behind
that handle, so that each device reaches only memory allocated for it and raises only its own
interrupts: AMD-Vi on the HP EliteBook 745 G6, and SMMUv3 on QEMU's virt board.

## The model

The unit of isolation is the requester, the PCI function an IOMMU identifies by bus, device and
function. Each requester a driver is bound to gets a translation of its own the first time the
Device Manager creates a device for it:

| Object | Lives | Holds |
|---|---|---|
| Translation (in the kernel, one per requester) | From the first `deviceCreate` naming the requester until the machine stops | The page tables the IOMMU walks for it, its device-address allocator and, on AMD-Vi, its interrupt remapping table |
| Device (`deviceCreate`, one per offer as now) | Until its last handle closes | The memory and message interrupts created through it |
| Allocation (`deviceAllocate`) | Until `deviceUnmap` or the end of its Device | Its pages, entered in the translation at device addresses no other allocation for the requester uses |

A device reaches the allocations of every Device made for its requester that still exists, and
nothing else. Usually that is one Device, the bound driver's; while a dead driver's memory is
[held](#when-a-driver-ends) it is two. A requester with no Device reaches nothing.

So the domain is per device rather than per driver process. One Xhci process drives both of the
laptop's xHCI controllers, and each controller reaches only what was allocated through its own
handle: neither needs the other's rings, and sharing a translation would let one controller's stray
writes reach the other's.
No driver gives one buffer to two devices, and a pageset records a single device
([`Pageset::device_`](include/kernel/pageset.h)); mapping one for several would need a list there.

Nothing else is mapped. A translated requester has no identity map and no bypass, and ATS, PRI and
PASID stay off: an AMD-Vi device table entry leaves IOTLB support clear and an SMMUv3 stream table
entry leaves EATS clear, so a device cannot present an address as already translated. There are two
exceptions. Ranges firmware says a device must reach at their own addresses (IVMD entries in AMD's
IVRS table) are mapped identity for the requesters firmware names. On SMMUv3, the interrupt
controller's doorbell page is mapped for every translated device ([Interrupts](#interrupts)).

A platform device behind an SMMU, which neither machine has, would need its stream ID from its
devicetree node's `iommus` property, and `DeviceDescription` a way to name the node.

### Device addresses

A translated device's addresses are allocated per translation from the ranges the memory map gives
as RAM, lowest first, above the first megabyte. That rule does three things:

- **A device address never names device registers.** Without ACS on the path, a switch routes a
  write inside a peer's BAR straight to the peer without passing the IOMMU, and AMD-Vi takes writes
  to 0xFEE00000–0xFEEFFFFF as interrupts whatever the page tables say. RAM ranges contain neither,
  on either architecture, without the kernel knowing the PCI host windows, which on the PC only the
  ACPI service learns.
- **`addressLimit` bounds the device address, not the page.** Addresses come out below 4 GB on any
  machine with a few gigabytes of RAM there, and the pages behind them can come from anywhere, so
  the Device Manager's DMA pools stop needing low memory.
- **`kDeviceContiguous` is a run of device addresses, not of memory.** A pool or a GPU buffer no
  longer needs a physically contiguous block, and `kOutOfBounds` for a run larger than the
  allocator's largest block applies only to untranslated devices. A run is aligned as an allocator
  block of its size would be, so drivers see the same alignment either way.

Physical pages are taken highest region first ([memory.md](memory/memory.md#physical-memory-layout))
and device addresses lowest first, so a device address is rarely its page's physical address. An
engine that bypasses the IOMMU, or a driver that assumes a physical address, then fails visibly
rather than working by coincidence.

An untranslated device, one that no IOMMU the kernel drives sits in front of, keeps today's
behavior: its addresses are physical, a contiguous run is contiguous memory, and nothing limits what
it reaches.

### Mapping and unmapping

`deviceAllocate` enters the pages before it returns. A new entry needs no invalidation on SMMUv3; on
AMD-Vi it does when the unit reports that it caches entries that are not present (NpCache).

`deviceUnmap`, and the end of a Device that still has memory, remove the entries, invalidate the
unit's caches for them, wait for the unit to confirm (AMD-Vi's COMPLETION_WAIT, SMMUv3's CMD_SYNC),
and only then release the pages. Every unmap waits. Linux batches invalidations because it maps and
unmaps for each transfer; here a translation changes when a driver binds, opens a connection or
creates a GPU buffer, and transfers copy through memory that stays mapped
([Block buffers](../drivers/README.md#block-buffers)), so the wait is rare.

For a translated device this enforces `deviceUnmap`'s contract instead of trusting it: a driver that
unmaps memory its device is still writing gets faults, not writes into pages the allocator has
since handed out.

## When a driver ends

The Device Manager already keeps a dead driver's Device
([When a driver ends](../drivers/README.md#when-a-driver-ends)), and with a translation that is what
holds the driver's memory: its allocations stay mapped beside the next binding's, at device
addresses the next binding is never given, so a device still working through rings from before
writes into memory no one else has.

What changes is when the manager lets go. It releases the kept Device once the device is known to
have been reset, rather than once a driver has taken it again:

- **The next driver says so.** `DriverProvider.bind` replies `reset :Bool`, true when bind reset the
  device before using it, as the virtio drivers, NVMe, Xhci and RTL8168 do. The default, false,
  keeps the memory held. AmdGpu answers false until it resets the GPU on bind.
- **The bus says so.** PciBus waking a function from D3hot without No_Soft_Reset resets it, and
  `wakeChild` would report that. A function-level reset, which PciBus does not issue, would too.

A device no driver takes again, and the GPU, keep the memory until the machine restarts, as now.

The kernel needs nothing new for this, and blocking the device instead would be enough for memory:
once the entries are gone and the unit has confirmed, the pages can be freed whatever the device
does. Holding is for the device's sake. A device whose DMA starts failing mid-transfer may wedge or
raise a fatal error until it is reset, and holding costs only memory that was already allocated, no
more than the driver had. The alternative considered, a kernel call through which a new binding
retires older ones, would still need to learn when a device was reset, which only its driver or bus
can tell, and an untranslated device would still need the manager to keep its Device.

A declined offer's Device closes at once, as now, since a declining driver has not started the
device. If one had, the device now faults rather than writing freed memory.

## Interrupts

Confining memory is not enough on the PC. A message interrupt is a write to 0xFEExxxxx, which AMD-Vi
does not translate through page tables, so without remapping a confined device could still send any
vector to any processor, and NMI, INIT and SMI messages besides. Interrupt remapping is part of the
guarantee, not an addition to it.

- **AMD-Vi.** Each translation has an interrupt remapping table. `interruptCreateMessage` takes an
  entry in the requester's table, fills in the vector and destination, and returns 0xFEE00000 and
  the entry's index as the address and data, so a device can raise only entries its table holds.
  Moving an interrupt to another processor rewrites the entry, without the driver reprogramming the
  device. A driver's device lets no INIT, NMI, ExtInt, LINT or system management message through.
  The kernel's own interrupt sources, the I/O APICs and HPET, appear in IVRS as special devices with
  requesters of their own. Their entries leave interrupts unremapped, which needs confirming against
  the AMD-Vi specification when it is written, and `deviceCreate` refuses those requesters. On AMD
  platforms the I/O APIC's requester is often the FCH's SMBus function, so the laptop's IVRS decides
  which function is out of reach.
- **SMMUv3.** A message is a write the SMMU translates like any other, so the doorbell's page is
  mapped into each translated device's tables at its own address, which lies outside every RAM
  range. Behind a GICv3 ITS that also isolates: the ITS takes the writer's device ID from the bus,
  so a device raises only events its own table holds. Behind a GICv2m frame, the only message
  controller HVF offers ([aarch64 notes](arch/aarch64/README.md)), any device that can write the
  frame can raise any of its lines. A forged one wakes another driver, which finds no work, as
  drivers already allow for, or floods it. Interrupt isolation under QEMU therefore needs TCG with
  `msi=its`.

## Faults

AMD-Vi records faults in its event log and SMMUv3 in its event queue, each with an interrupt. The
kernel logs a fault with the requester, device address and access, and the process holding the
requester's newest Device, and counts faults per device for the
[Stats service](../services/stats.md). Logging is rate-limited, since a device looping on a bad
address faults at bus speed. The access is blocked either way; what remains open is whether the
Device Manager, told through a signal on the Device, should end the driver.

## The kernel's part

The IOMMU drivers belong in the kernel, since they are the boundary: a user-space driver for the
IOMMU would hold every page. A generic part, `kernel/iommu/`, keeps the requester table, the
translations and their address allocators behind a small interface to each kind of unit; AMD-Vi
lives beside the PC machine code, SMMUv3 beside the virt board's.

Discovery:

- **The PC.** IVRS is walked as the MADT and FADT are
  ([firmware_tables.h](machine/pc/include/machine/firmware_tables.h)). For each unit the kernel
  takes the highest IVHD type it understands, which gives the unit's registers, segment and
  requesters, including aliases (a requester the unit sees in place of another, as for a function
  behind a PCI-to-PCI bridge) and special devices. IVMD entries give the unity ranges. The kernel
  reaches the unit's own PCI function through ECAM, found in MCFG, to program its event interrupt.
- **The virt board.** The devicetree's `arm,smmu-v3` node, and the PCIe node's `iommu-map`, which
  maps a requester to a stream ID, with `msi-map` beside it for the ITS. QEMU puts the SMMU only in
  front of the PCIe root complex, so the virtio-mmio transports stay untranslated. The kernel cleans
  its table writes to memory unless the node is `dma-coherent`.

Enabling. Translation starts once the memory manager is up and before the first user process, with
every requester blocked except for IVMD's unity ranges: an AMD-Vi entry valid, translating and
permitting neither reads nor writes; an SMMUv3 entry set to abort. The kernel does no DMA of its
own, so nothing it needs stops. A device firmware left mastering, such as an xHCI controller under
the firmware's legacy USB support, faults until its driver resets it. Firmware that left the IOMMU
enabled at the hand-off is disabled and programmed afresh.

Structures:

- **AMD-Vi.** A device table sized to the highest requester IVRS describes (32 bytes an entry, 2 MB
  for a whole segment), a command buffer, an event log, a domain ID per translation, and three-level
  tables for 39-bit device addresses.
- **SMMUv3.** A two-level stream table with a 16 KB second level for each bus in use, stage 1 with
  one context descriptor per stream, an ASID per translation, and three-level tables with a 4 KB
  granule in the VMSAv8-64 format the kernel's own aarch64 tables use.

A last-level table maps 2 MB in a 4 KB page, so tables come to about 0.2% of what they map. They are
not charged; the memory they map is charged as `deviceAllocate`'s already is.

Out of user space's reach:

- **The units' registers.** `pagesetCreatePhysical` refuses them, as it refuses RAM. Otherwise any
  holder of `physical-memory`, among them the ACPI service running firmware's bytecode, could turn
  translation off.
- **The unit's PCI function.** Its configuration space holds AMD-Vi's base address. PciBus can
  write it and must leave it alone; it is trusted with that as it is with the requesters it
  publishes.

Suspending. The units lose their registers in S3, and their tables, in RAM, survive. The kernel
restores the registers and invalidates everything before devices resume, alongside the I/O APICs in
[suspend.md](suspend.md#waking).

## Interface changes

- `deviceCreate` resolves the requester to a unit, or to none, and refuses with `kAccessDenied` a
  requester the kernel keeps for itself.
- `deviceAllocate` reports device addresses, which `addressLimit` bounds; the pages are anywhere.
- `deviceUnmap` and `interruptCreateMessage` keep their signatures.
- `objectInfo` on a Device reports whether it is translated, and the Device Manager logs one info
  line naming the bound devices that are not, as it names those it powered down.
- `DriverProvider.bind` replies `reset`, and `wakeChild` reports whether waking reset the function.
- libvirtio accepts `VIRTIO_F_ACCESS_PLATFORM`, which QEMU's virtio-pci devices offer with
  `iommu_platform=on` and need before their DMA goes through the IOMMU. It accepts only
  `VIRTIO_F_VERSION_1` beyond what each driver asks for today
  ([transport.cpp](../library/virtio/transport.cpp)).

## What a translation does not cover

- **Untranslated devices.** The virtio-mmio transports on the virt board, and every device on a
  machine whose IOMMU the kernel does not drive: QEMU's PC unless it is given `amd-iommu`, and the
  Raspberry Pi.
- **Peers.** A driver can give its device any address, a peer's BAR included, and where nothing on
  the path implements ACS that write can reach the peer without passing the IOMMU. Functions that
  can reach one another this way form an isolation group, which only PciBus, reading configuration
  space, can work out; it should publish groups and the manager log them. On these processors the
  GPU, both xHCI controllers, HDA and the MP2 are usually functions of one device behind one
  internal bridge, which makes them the group to check on the laptop.
- **The GPU's carve-out.** The integrated GPU reaches its firmware-reserved memory by its own path,
  not through the IOMMU, and AmdGpu holds `physical-memory` to map it, which lets it map, from the
  processor, any range the kernel does not allocate.
- **Unity ranges**, for the requesters IVMD names.
- **Before translation starts:** the firmware and the boot loader.
- **What a device writes into its own memory.** A confined device can still hand its driver
  malformed rings and completions. For the threat model to include a device's firmware, and not
  only its driver, each driver has to treat what its device writes as untrusted input, checking
  indices, lengths and identifiers before using them. That is a review per driver, starting with
  Wi-Fi, Ethernet and USB, whose devices parse what arrives from outside. Until then a device that
  takes over its driver gains the driver's authority, though still no other memory.
- **Denial of service.** A device can stall, flood interrupts, or fail its own transfers.

## The threat model

With AMD-Vi translating and remapping interrupts on the laptop,
[security.md](../security.md#threat-model) brings DMA into scope for translated devices. A driver
compromised through its input, or device firmware compromised through its own (the Wi-Fi card's
firmware parses frames from the air), reaches only its device's memory and raises only its device's
interrupts: not the kernel's memory, other processes', or other devices'. A
[GPU](../security.md#gpu) client that escaped its context's address space would be confined to the
GPU's translation, which holds other clients' buffers but nothing outside the GPU. The limits above
are listed there with it.

## Testing

- **SMMUv3 under QEMU.** `tools/run.py --iommu` adds `iommu=smmuv3` to the virt machine and moves
  the virtio devices to virtio-pci with `iommu_platform=on,disable-legacy=on`, so the virtio drivers
  run translated. The entropy device stays on virtio-mmio, keeping that transport and the
  untranslated path covered. The xHCI controllers, and the hardware set's AHCI and NVMe, are on
  PCIe already. The SMMU is part of QEMU's device model, so it should not depend on the accelerator;
  that is untried. HVF keeps GICv2m, and a TCG run with `msi=its` covers interrupt isolation. Once
  the suite passes with `--iommu`, it becomes the default.
- **AMD-Vi under QEMU.** QEMU 11.1.2 offers `-device amd-iommu,intremap=on` on q35 and builds an
  IVRS for it. How complete its model is has not been tried; if it holds up, the AMD-Vi code can be
  written and tested before the laptop sees it, and the x86 run takes the same `--iommu`.
- **A device that must fail.** QEMU 11.1.2's `iommu-testdev` is a PCI function that writes a pattern
  to a device address its registers name and reports whether the transfer succeeded. A driver for it
  in the suite would check that an address it allocated succeeds, and that one outside its
  allocations and one allocated for another device fail and are logged. The device reads the
  pattern back from a physical address, which the driver does not know, so the check may have to
  rest on its result register and the kernel's fault log.
- **Held memory.** `rebindFailedDriver`, or a sibling of it, ends a translated device's driver and
  checks that the kept Device is released only after the next bind reports a reset, and that no
  fault is logged.
- **The laptop.** The suite and ordinary use with the event log empty, across every device that
  does DMA: the GPU (graphics, compute, SDMA, VCN, display and the PSP's firmware loads), Wi-Fi,
  Ethernet, NVMe, HDA, xHCI and the MP2, and through suspend and resume.
- **Cost.** Nothing has been measured. Suite time with and without `--iommu`, under HVF and TCG, is
  to be recorded with the command, configuration and date. QEMU translates each access in software,
  so translated devices will be slower there; on hardware the cost is IOTLB misses, which tables
  that rarely change keep few.

## Phases

1. **Discovery.** IVRS and the SMMU's devicetree nodes are parsed and logged, and nothing
   translates. On the laptop this settles what firmware decides: whether IVRS is published at all
   (firmware can make it depend on a virtualization setting), its units, aliases, special devices
   and IVMD ranges, and whether the IOMMU is left enabled at the hand-off.
2. **SMMUv3** under QEMU: blocked requesters, translations and device addresses, unmaps that wait,
   the doorbell mapping, fault logging and suspend, with libvirtio's feature and `--iommu`.
3. **The Device Manager:** holding until reset, the bind reply, `wakeChild`'s report, the line
   naming untranslated devices, and PciBus's isolation groups.
4. **AMD-Vi translation**, under QEMU if its model allows, then on the laptop, with interrupts not
   yet remapped.
5. **AMD-Vi interrupt remapping**, after which [security.md](../security.md) changes as above.

Reviewing each driver for what its device writes follows, outside these phases.

## Open questions

- **Does every engine of the Picasso GPU reach system memory through AMD-Vi?** AmdGpu already puts
  device addresses in the GART and the GPU's page tables. The PSP's firmware loads and the display
  engine are the ones to watch: an engine that bypasses the IOMMU reads the wrong pages once device
  addresses differ from physical ones.
- **Which functions share an isolation group on the laptop**, and does any requester alias another?
- **Should a device that faults have its driver ended?**

# User-space drivers

Drivers run as services. The Device Manager matches device identifiers against
manifests and passes each driver handles for its register windows, interrupts,
DMA pool and optional bus transport. Kernel object rights restrict those handles.
There is no IOMMU, so these restrictions do not isolate device DMA from physical RAM.

```text
devicetree / firmware -> kernel device table -> Device Manager -> DriverProvider.bind
                                                    ^                   |
                                           bus publication              v
applications -> DeviceRegistry.open("block/0") -> DeviceProvider -> Block
```

On the PC the kernel's table holds two entries, the firmware scanout and the ACPI
service; everything with an `acpi:` identifier is published by that service, which
owns the namespace and the interpreter in user space. See
[services/acpi/acpi.md](../services/acpi/acpi.md).

## Enumeration and matching

The kernel normalizes firmware descriptions into a versioned device table, exposed
read-only by `pagesetDeviceTable`. The layout is in
[device_table.h](../common-include/desktop/device_table.h), with validation shared
through `common/device_table.cpp`. Nodes contain parent relationships, ordered
identifiers, register windows, interrupt descriptions, I/O port ranges and optional
framebuffer layouts.

Identifier prefixes distinguish firmware and bus naming schemes:

- `dt:virtio,mmio`: devicetree compatible string.
- `acpi:PNP0501`: ACPI hardware or compatible ID.
- `firmware:framebuffer`: the active UEFI scanout and its pixel layout.
- `pci:1af4:1001`: PCI vendor/device pair.
- `pci-class:01:80:00`: PCI class, subclass and programming interface.

The manager considers identifiers in order, with specific identities before generic
class matches. A driver can decline `bind` with `kNotFound`, allowing another match
to be tried. This is required for virtio-MMIO slots: the compatible string describes
the transport, while its DeviceID register identifies the attached device or an
empty slot.

Binding passes are serialized across boot discovery, explicit rescans, and bus
publication. A device is offered to the next matching driver only after the
previous driver declines. This also keeps two clients from consuming replies on
the same child transport. Bus publication and enumeration-complete handlers remain
runnable while the active binding pass waits.

Firmware enumeration remains in the kernel. PCI and USB bus drivers publish their
own children through device-manager channels. A manifest's `bus` permission grants
that channel; ordinary drivers cannot publish arbitrary hardware resources.
The first register window of a PCI host bridge is ECAM configuration space on both
supported QEMU machines. The PC target uses q35.

PciBus sizes each function's memory BARs with memory decoding disabled, which leaves
the function's ranges unreachable while it runs. It does not size a function whose
BARs contain the start of a register range the device table gives another device,
such as `firmware:framebuffer`, which the kernel console and FirmwareFb write to
without coordinating with PciBus. That function is published with configuration
space and no BARs, since a BAR's size cannot be read without moving it. On a Ryzen 5
Pro 3500U, a kernel console write during sizing of the integrated GPU left the
writing processor unresponsive, and the next TLB shootdown timed out waiting for
it; QEMU does not reproduce this. `claimedFunctions` in [pcibus.cpp](pcibus/pcibus.cpp) finds
the owning function by reading BARs only.

## Authority and binding

The kernel gives the Loader a System handle with all rights. The Loader grants
manifest-selected subsets to services through `kAuxSystem`, including transfer
but excluding duplication. Physical, contiguous and scattered pageset creation,
interrupt allocation and I/O port grants each require their corresponding System right.

A driver normally uses handles prepared by the Device Manager. Some drivers receive
additional rights explicitly, such as VirtioGpu's scattered-memory allocation.
The manifest records startup grants; subsequent handle transfer can delegate them.
See [manifest.h](../services/loader/manifest.h) for accepted keys and validation.

`DriverProvider.bind` receives the device description and handles and returns a
`DeviceProvider` channel. A pageset can begin before the device's registers: drivers
must apply `registerOffset`. Additional windows are requested by index. A PCI
function's BAR indices remain stable, including empty BARs.

`DeviceProvider.connect` creates a class-interface connection for each caller.
The Device Registry lists and opens names such as `block/0` and `entropy/0`.
A class interface is one Cap'n Proto interface per channel. See
[devicemanager.capnp](../services/devicemanager/device.capnp).

## Interrupts

Interrupt objects are waitable through ports. Wired interrupts mask the line in the
ISR and queue a deferred call. The deferred call signals the object at dispatch
level; the driver services the device and calls `interruptAck` to unmask it.

Preserve these rules when changing interrupt handling:

- Do not signal an object directly from a device ISR: its locks are at a lower IRQL.
- Mask a level-triggered line before the architecture stub sends end-of-interrupt.
- Clear the device's interrupt source before acknowledging the kernel object.
- Remove the handler during teardown and synchronize with dispatch already in flight.
- Keep ISR/deferred-call state valid independently of an interrupt object's lifetime.

Per-line arrival counts and deferred calls outlive individual objects. Deferred
work looks up the live object under a registry lock shared with destruction.
Interrupt counts preserve arrivals while a driver handles earlier work.

`interruptCreateMessage` allocates a message interrupt and returns the address/data
pair to program into the device. PCI helpers enable memory decoding and bus mastering
and configure MSI-X with MSI fallback. Virtio drivers program message interrupts
after transport reset. Drivers do not need architecture-specific MSI addresses.

x86-64 provides wired lines and message vectors. AArch64 supports GICv3 ITS and
GICv2m message delivery; the devicetree selects the controller. See the
[aarch64 notes](../kernel/arch/aarch64/README.md) for their mapping.

## Register mappings and DMA

Non-RAM register windows can use device cache attributes. Memory covered by the
kernel's write-back direct map cannot use conflicting cache types. The pageset's
`directMapped()` property controls this; a physical pageset can still represent
RAM, as the boot archive and device table do. Copy-on-write also requires direct-
mapped memory because copying uses the direct map.

The Device Manager allocates a contiguous DMA pool per device. The manifest `dma`
field selects its size: absent means 256 KiB, zero means no pool, and nonzero values
must be page-sized powers of two up to 4 MiB. Drivers suballocate the pool. Physical
allocation supports a maximum-address limit, but not arbitrary alignment or boundary
constraints; individual drivers must lay out suballocations appropriately.

`pagesetCreateScatter` returns resident pages and their physical addresses for
protocols that accept scattered backing, such as virtio-gpu. Ordinary caller
pagesets are not pinned DMA buffers. Block transfers copy through driver-owned DMA
memory and can return partial transfers according to buffer capacity.

Physical addresses are currently bus addresses. Adding an IOMMU/SMMU requires a
per-device mapping and lifetime API; the current physical-address interface is not
sufficient for isolation.

## I/O ports

x86-64 has a second address space that registers cannot be mapped into, and the legacy
devices a PC still describes in its ACPI namespace live there. `_CRS` I/O descriptors
become the `ports` list the ACPI service publishes and the `Device` a driver is bound
with, and `ioPortsGrant` opens a range for the calling process.

The ACPI service itself is granted the whole space in one call. AML reaches a port
through an OperationRegion that is not known about until the method holding it runs,
and ACPICA has no callback that says which ports a method is about to touch, so there
is no narrower set to ask for. That service also holds `physical-memory`, which makes
the process running firmware-supplied bytecode an authority over all of RAM.

Permission is the processor's own: each processor's task state segment carries an I/O
permission bitmap, and the thread switch opens what the incoming process holds and closes
what the outgoing one did. A grant lasts for the life of the process and cannot be
returned. A range is not exclusive, so two processes granted the same ports both reach
them, exactly as two pagesets over one physical page both reach it.

The authority is a manifest `system` right, `io-ports`, rather than something the Device
Manager mints. A pageset names the physical addresses it covers, so the manager can make
one that reaches a device's registers and nothing else; there is no object that names a
port, so the right is authority over the whole space and the ports a driver asks for are
the ones its device description gave it. A driver holding `io-ports` is trusted not to ask
for others, which is the same trust `physical-memory` already carries.

Nothing on aarch64 has an I/O space: no device node carries ports and `ioPortsGrant`
answers `kNoCall` once it has checked the handle, the right and the range.

## Virtio and class protocols

`libvirtio.so` supplies modern MMIO and PCI transports and virtqueues. Legacy MMIO
is unsupported; QEMU runs with `virtio-mmio.force-legacy=false`. Device drivers
select the transport at bind time and otherwise share device logic.

Class schemas live beside this document: [Block](block.capnp), [Display](display.capnp),
[GPU](gpu.md), [Entropy](entropy.capnp), [Keyboard](keyboard.capnp) and [Pointer](pointer.capnp). [USB](usb.capnp)
and [ATA](ata.capnp) are bus transports rather than classes: each is what one controller driver
gives one device driver. Small data travels in messages; bulk transfers use pagesets.
`Block.flush` supplies the durability barrier required by filesystem commits.

On macOS, the optional [UTM graphics runtime](../tools/utm/README.md) presents a
Venus-capable virtio-gpu PCI function on both guest architectures. The existing 2D
display interface continues to work on that function. A negotiated function also exposes
native Venus contexts, blob resources, fenced submission and direct blob scanout through
`Display.accelerator`; the compositor probes allocation and mapping but continues to use the
2D CPU path until the Vulkan drawing backend is connected.

RPC handles are fixed named fields, transferred separately from payload bytes.
The schema field indicates presence; generated code verifies the transferred kind.
Lists of handles are not supported, so variable resource collections use repeated
requests. A per-caller channel identifies a connection; it does not expose peer
credentials.

## Device removal and USB

Bus publication returns a monotonic identity removable only through the publishing
bus channel. Children can include a transport and PCI requester ID. Class names are
not reused during a boot. Removal stops new opens, cancels driver work and withdraws
the public device; stale operations fail against detached state.

`DeviceRegistry.watch(class, generation)` returns complete membership snapshots.
A current generation waits for change; zero returns immediately. A slow consumer
can observe the latest state without receiving every intermediate transition.

Xhci supports PCI and platform-MMIO controllers, one interrupter, up to 32 slots,
4 KiB pages and 32/64-byte contexts. Command, event and transfer rings enforce cycle
and alignment rules. Transfers copy through its DMA pool. Control, bulk and interrupt
transfers support short packets, stalls, endpoint reset and cancellation;
isochronous transfers are unsupported.

The interrupt pump clears USBSTS.EINT and then IMAN.IP before draining events,
and acknowledges the kernel interrupt before clearing ERDP.EHB. EHB suppresses
new interrupts during servicing; releasing it before the kernel acknowledgement
could let that acknowledgement discard a notification for an unprocessed event.
The controller register ordering also follows the
[Linux xHCI interrupt handler](https://codebrowser.dev/linux/linux/drivers/usb/host/xhci-ring.c.html#3177).
Debug logging records endpoint transfer submissions and completions. Timeouts log
the expected TRB, request size, controller status and software event dequeue address.

Control and bulk transfers share a device-wide bounce buffer and lock, and time out
after five seconds. Interrupt endpoints instead have a page of their own and a lock of
their own, and never time out: an interrupt IN stays pending until the device reports,
so a deadline would abandon a queued TRB the controller still owns, and a device-wide
lock would let one waiting endpoint block every other transfer to the same device.

The driver performs standardized xHCI firmware ownership handoff and rejects a
controller that does not release ownership. It selects a usable configuration with
alternate setting zero. Hub support covers USB 2 and SuperSpeed hubs, nested routing
and recursive disconnect within the xHCI depth limit.

UsbStorage handles `usb-class:08:06:50` (SCSI transparent, Bulk-Only Transport),
publishes LUN 0 as Block, and validates command/status wrappers. It supports capacity,
read/write, write-protect detection and cache synchronization, with stall and reset
recovery. Requests are serialized and split into transfers of at most 64 KiB.
UAS, CBI, other published LUNs and optical media are unsupported.

UsbKeyboard and UsbPointer share `usbhid/`: `report.cpp` parses input report
descriptors into fields, and `interface.cpp` reads the descriptor, selects report
protocol, sends Set_Idle and reads reports off the interrupt endpoint. Each driver
then binds only what it can read -- keyboard-page fields for one, two axes and a
button for the other -- so both can claim the same identifiers and decline what the
other is for, as the two virtio input drivers do.

The keyboard reports presses and releases as the difference between successive
reports, and generates its own repeats after 500 ms at 30 per second, HID having no
repeat of its own. The pointer reads the report that carries a position, is absolute
when its X field is, and answers `Pointer.axes` with that field's logical range.
Output reports are unsupported, so keyboard LEDs do not light. A device is bound to
one driver, so a single interface reporting both a keyboard and a pointer is
published as whichever claims it first; separate interfaces, as a keyboard-and-mouse
receiver has, are published separately.

The PC's second set is also where a relative pointer is covered: its mouse says how far it moved
where every tablet in the other sets says where it is.

The headless suite tests a USB disk at boot and removal/reinsertion through an
external hub. For manual attachment, `tools/run.py <mode> <arch> --usb` prints a
loopback QEMU monitor port and the relevant `device_add`/`device_del` commands.

## PS/2

The 8042 is a PC's other input path and the one a machine has before any bus is enumerated: a
laptop's built-in keyboard and touchpad are usually behind one. Three programs, split the way
AHCI's two are. `I8042` owns the registers, both interrupt lines and the command sequencing, and
publishes one child per port that passed its interface test, as `ps2:port1` and `ps2:port2` with a
shared `ps2:port`. `Ps2Keyboard` and `Ps2Mouse` both claim `ps2:port`, send Identify, and decline
what the other is for: a keyboard answers 0xab and a pointer answers 0x00, 0x03 or 0x04, and the
ports are not typed, so which is which is the device's answer rather than the port's number.

Two devices are bound rather than one, because the firmware describes the controller and its
second port separately: `acpi:PNP0303` carries the I/O ranges and the first port's line and
`acpi:PNP0F13` carries only the second port's. Either may be offered first, so neither bind
declines for want of the other.

[Ps2Port](ps2.capnp) is the transport: one byte out and the bytes it answered with, and a stream
of what the device sent on its own. A command waits a second, which is what a reset takes -- the
device runs its own self test before replying -- so a driver asks for the number of bytes its
command actually answers with. Bytes are routed to a port by the status register's auxiliary bit
rather than by which line was raised, which is what lets one drain serve both and lets a command
tell its own answer from a report the other device sent meanwhile.

Translation stays on, so the keyboard is asked for scan code set 2 and the controller turns it into
set 1, which is what `Ps2Keyboard` decodes. It reports a make for a key already down as a repeat:
a PS/2 keyboard produces its own typematic repeat and says nothing to distinguish it from a fresh
press but that no break came in between. `Ps2Mouse` asks for the wheel with the sample-rate knock,
reports relative motion, and resynchronises on the always-set bit of a packet's first byte.

Keyboard LEDs, the keypad, the function keys and the Windows keys are unreported: `Key` has no name
for them. Hot plug, `Resend`, the five-button wheel packet's extra buttons and horizontal scrolling
are unsupported. There is no 8042 on the virt board, which has no I/O space at all.

## AHCI and SATA

Ahci handles `pci-class:01:06:01` and is a bus rather than a block driver: a controller has up to
thirty-two ports and a machine can boot with a disk on each. It owns the register window, the DMA
pool, the single message interrupt and each port's command list, received-frame area and command
table, and it publishes one child per port whose link is up, as `ata:disk` or `ata:packet`
according to the port's signature. AtaDisk takes `ata:disk` and publishes Block; nothing takes
`ata:packet`, so optical media are enumerated and left unbound.

The split follows what each half can know. A controller knows a port has something on it and how
fast the link negotiated; what makes that thing a disk is the ATA command set, which is the disk
driver's. So [AtaPort](ata.capnp) carries a command rather than a read: its fields are those of a
host-to-device register frame, and the controller assembles the frame, points its engine at its own
DMA memory and reports the task file registers back. The command is structured rather than a frame
of the driver's own bytes, so that a driver cannot set the frame type, the port multiplier port or
the C bit -- none of which are its to choose.

AtaDisk hands the caller's pageset straight on to Ahci rather than copying through a buffer of its
own; only its IDENTIFY answer needs memory it allocates. It uses 48-bit commands where the device
reports them enabled and 28-bit ones otherwise, reads capacity and logical sector size out of
IDENTIFY, and flushes with FLUSH CACHE EXT or FLUSH CACHE. A device that caches writes and offers
neither is the one case `Block.flush` answers `kNoCall` for; a device with no write cache is
answered as though it had flushed one, because there is nothing volatile to lose.

One command is outstanding per port. A non-queued command owns the task file registers until the
device gives them back, so several would need the native queued commands this does not implement,
and a port's `AsyncMutex` is what admits one at a time. A command is given five seconds; one that
fails or is abandoned leaves the engine holding a slot the driver has stopped waiting for, so the
port is stopped, its errors cleared and its engines restarted before the next command is issued.

Port multipliers, enclosure services, hot plug, staggered spin-up beyond setting the bit, native
command queuing, power management and the packet command set are unsupported.

Both QEMU machines have a second device set, which replaces virtio devices with the
emulated equivalents of real ones so that the drivers a real machine needs can be
booted. `ninja run-hardware`, or `tools/run.py <mode> <arch> --hardware`, boots it
from the same build. Storage uses the four disk images on SATA behind
an ICH9 AHCI controller in place of the virtio-blk devices. Input on the PC is the PS/2 keyboard
and mouse of the machine's own 8042, which is why the first set builds the machine with
`i8042=off`: the controller is part of a PC rather than something plugged into one, so the only
way to keep the virtio set free of it is not to have it. The virt board has no 8042 and uses a USB
keyboard and a USB tablet on the xHCI instead, which is what makes `drivers/usbhid` run. q35 carries an
AHCI controller of its own, so on the PC the drives plug into the machine's and the
firmware boots the first of them through its own AHCI driver; the virt board has no
storage controller, so one is added. On x86, hardware mode also replaces virtio-gpu
with an OVMF-initialized standard VGA adapter, driven through the
[firmware framebuffer](firmwarefb/README.md). AArch64 retains virtio-gpu. This tests
the UEFI display handoff without relying on a QEMU-specific display driver.

There is no PCI rescan, general power management, legacy USB- or IDE-controller support
or automatic driver restart/rebind policy.

# User-space drivers

Drivers run as services. The Device Manager matches device identifiers against
manifests and passes each driver handles for its register windows, interrupts,
DMA pool and optional bus transport. Kernel object rights restrict those handles.
There is no IOMMU, so these restrictions do not isolate device DMA from physical RAM.

```text
ACPI / devicetree -> kernel device table -> Device Manager -> DriverProvider.bind
                                               ^                   |
                                      bus publication              v
applications -> DeviceRegistry.open("block/0") -> DeviceProvider -> Block
```

## Enumeration and matching

The kernel normalizes firmware descriptions into a versioned device table, exposed
read-only by `pagesetDeviceTable`. The layout is in
[device_table.h](../common-include/desktop/device_table.h), with validation shared
through `common/device_table.cpp`. Nodes contain parent relationships, ordered
identifiers, status, register windows and interrupt descriptions.

Identifier prefixes distinguish firmware and bus naming schemes:

- `dt:virtio,mmio`: devicetree compatible string.
- `acpi:PNP0501`: ACPI hardware or compatible ID.
- `pci:1af4:1001`: PCI vendor/device pair.
- `pci-class:01:80:00`: PCI class, subclass and programming interface.

The manager considers identifiers in order, with specific identities before generic
class matches. A driver can decline `bind` with `kNotFound`, allowing another match
to be tried. This is required for virtio-MMIO slots: the compatible string describes
the transport, while its DeviceID register identifies the attached device or an
empty slot.

Firmware enumeration remains in the kernel. PCI and USB bus drivers publish their
own children through device-manager channels. A manifest's `bus` permission grants
that channel; ordinary drivers cannot publish arbitrary hardware resources.
The first register window of a PCI host bridge is ECAM configuration space on both
supported QEMU machines. The PC target uses q35.

## Authority and binding

The kernel gives the Loader a System handle with all rights. The Loader grants
manifest-selected subsets to services through `kAuxSystem`, including transfer
but excluding duplication. Physical, contiguous and scattered pageset creation
and interrupt allocation each require their corresponding System right.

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
sufficient for isolation. There is no user-space port-I/O permission mechanism.

## Virtio and class protocols

`libvirtio.so` supplies modern MMIO and PCI transports and virtqueues. Legacy MMIO
is unsupported; QEMU runs with `virtio-mmio.force-legacy=false`. Device drivers
select the transport at bind time and otherwise share device logic.

Class schemas live beside this document: [Block](block.capnp), [Display](display.capnp),
[Entropy](entropy.capnp), [Keyboard](keyboard.capnp), [Pointer](pointer.capnp) and
[USB](usb.capnp). Small data travels in messages; bulk transfers use pagesets.
`Block.flush` supplies the durability barrier required by filesystem commits.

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

The headless suite tests a USB disk at boot and removal/reinsertion through an
external hub. For manual attachment, `tools/run.py <mode> <arch> --usb` prints a
loopback QEMU monitor port and the relevant `device_add`/`device_del` commands.

Both QEMU machines have a second device set, which replaces virtio devices with the
emulated equivalents of real ones so that the drivers a real machine needs can be
booted. `ninja run-hardware`, or `tools/run.py <mode> <arch> --hardware`, boots it
from the same build. Input is so far the whole of it: a USB keyboard and a USB tablet
on the xHCI, in place of virtio-keyboard and virtio-tablet.

There is no PCI rescan, general power management, legacy USB-controller support or
automatic driver restart/rebind policy.

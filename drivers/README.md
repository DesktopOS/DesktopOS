# User-space drivers

Drivers run as services. The Device Manager matches device identifiers against
manifests and passes each driver handles for its register windows, interrupts,
DMA pool, optional bus transport, and a [device handle](#devices) through which it
asks the kernel for everything else its device needs. Kernel object rights restrict
those handles. Where no IOMMU translates, which is everywhere but a PC with an AMD-Vi
or VT-d unit and QEMU run with `--iommu`, these restrictions do not isolate device DMA from
physical RAM: a driver can still program its device to reach any address.

```text
firmware / boot loader -> kernel device table -> Device Manager -> DriverProvider.bind
                                                    ^                   |
                                           bus publication              v
applications -> DeviceRegistry.open("block/0") -> DeviceProvider -> Block
```

The kernel's table holds the firmware scanout, any disks the boot loader placed in
memory, and the firmware's description of the machine. A service in user space reads
that and publishes the devices in it: the [ACPI service](../services/acpi/acpi.md) on a
PC, which owns the namespace and the interpreter, and the
[Devicetree service](../services/devicetree/devicetree.md) on an ARM machine. Neither
publishes a device on an I2C or SPI bus, which its controller's driver does. See
[i2c.md](i2c.md).

[Sound devices](audio.md) describes the `audio-output` and `audio-input` device classes
and the QEMU virtio sound driver. [HDA sound](hda.md) covers the HP laptop's
AMD controller and Realtek analog codec, and [IntelAudio](intelaudio/README.md) the XPS 13's
speakers and microphones, on SoundWire behind an Intel controller and its audio DSP, and its
monitors' sound.
[USB sound devices](usbaudio.md) covers headsets, adapters and speakers of the USB Audio Class.

[Ethernet devices](ethernet.md) describes the `ethernet` device class, the QEMU
virtio network driver and the laptop's Realtek RTL8168ep driver.
[Wi-Fi](wireless.md) describes the `wireless` class, the simulated radio and the driver
for the laptop's Intel Wireless-AC 9260. [Bluetooth](bluetooth.md) describes the
`bluetooth` class, its driver, which pairs with LE mice and publishes them as HID devices, under
QEMU and on that card's Bluetooth half, and reaches the XPS 13's controller and an M1 Pro MacBook
Pro's over PCIe, and the bluetooth service that keeps their bonds.
[The TPM](tpm.md) describes the `tpm` class and the driver for discrete and firmware TPMs. [Cameras](camera.md) describes the `camera` class and the driver for USB
cameras. [Sensors](sensors.md) describes the `sensors` class, which devices of other
classes present as well, for temperatures and fan speeds. [The XPS 13 proposal](xps13-proposal.md) plans bringing up a Dell XPS 13
DX13260, an Intel Wildcat Lake laptop.

## Enumeration and matching

The kernel normalizes firmware descriptions into a versioned device table, exposed
read-only by `pagesetDeviceTable`. The layout is in
[device_table.h](../common-include/desktop/device_table.h), with validation shared
through `common/device_table.cpp`. Nodes contain parent relationships, ordered
identifiers, register windows, interrupt descriptions, I/O port ranges and optional
framebuffer layouts.

Identifier prefixes distinguish firmware and bus naming schemes:

- `dt:virtio,mmio`: devicetree compatible string.
- `firmware:acpi` and `firmware:devicetree`: the firmware's description of the machine.
- `acpi:PNP0501`: ACPI hardware or compatible ID.
- `firmware:framebuffer`: the screen firmware or the boot loader lit, and its pixel layout.
- `firmware:ramdisk`: a disk image the boot loader placed in memory, served by
  [RamDisk](ramdisk/ramdisk.cpp). See [RAM disks](../kernel/boot.md#ram-disks).
- `pci:1af4:1001`: PCI vendor/device pair.
- `pci-class:01:80:00`: PCI class, subclass and programming interface.

The manager considers identifiers in order, with specific identities before generic
class matches. A driver can decline `bind` with `kNotFound`, allowing another match
to be tried. This is required for virtio-MMIO slots: the compatible string describes
the transport, while its DeviceID register identifies the attached device or an
empty slot.

Drivers are declared by their manifests' `devices` keys, and a driver's first
service is named `driver.<name>`, which the Device Manager's `driver.*` grant
reaches (see [Declared use](../library/loader.md#declared-use)). At startup the Device
Manager reads the boot archive's manifests, which cover the drivers needed to mount
the system volume, and binds only drivers whose programs are in the archive. Once
the Loader has mounted the volume it calls `rescan`, and the manager first reads
`/Desktop/Manifests` there, so a driver whose program is only on the volume
has its manifest only on the volume.

Each driver is one process. The manager opens its service once and sends `bind` on
that channel for every device the manifest matches, so a machine with two xHCI
controllers, such as the HP laptop, has one Xhci process driving both. A driver
therefore keeps its state per bound device.

Binding passes are serialized across boot discovery, explicit rescans, and bus
publication. A device is offered to the next matching driver only after the
previous driver declines, which also keeps two clients from consuming replies on
the same child transport. A declining driver replies before its handler returns
and closes the handles it was sent, so the manager claims a device's wired
interrupt line once, on the first offer, and sends each driver a duplicate; it
closes its own handle once a driver takes the device or its bus removes it. A line
the driver already holds comes with no handle ([Wired lines](#wired-lines)). A
driver may therefore find arrivals counted during an earlier driver's probe, which
acknowledging before reading the device's work discards. Bus publication and
enumeration-complete handlers remain runnable while the active binding pass waits.

### Starting devices

Within a pass, devices start alongside one another. Each is offered to its drivers
in turn, as above, as soon as the bus that published it, and its supplier if its bus
named one, have been offered theirs; a device published while a pass runs is started
by that pass. A driver is sent one `bind` at a time, in the order its devices reached
it, so no driver handles two binds at once, and devices one driver takes are named in
the order they were found. Devices of one class taken by different drivers are named
in the order their binds finish, which can differ from one boot to the next.

A supplier is a device its bus published earlier that the device depends on beyond
the bus (`supplier` in `DeviceManager.publish`, [device.capnp](../services/devicemanager/device.capnp)).
It is started before the device, resumed before it and suspended after it. PciBus
names a GPU's function 0 as the supplier of an HD audio function beside it, whose
codec is part of the display engine the GPU's driver brings up, as Linux links the two
(`quirk_gpu_hda`).

With the `device` [trace category](../library/trace.md), each device's start is an
asynchronous span named `start` and the device's name. It opens once the first
driver it is offered to is free and closes after its last offer, so it includes a
wait for a later driver busy with another device, and the time the Loader takes to
start a driver's program. Suspends and resumes are spans of their own, `suspend` and
`resume` with the device's name.

A device no hardware describes is named on the boot command line:
`software=wirelesssim` makes the manager offer `software:wirelesssim`, with no
registers, interrupt or ports, to whichever driver's manifest claims that identifier.
Names are comma-separated. It is how a driver that simulates hardware is bound in a test
run: the [simulated radio](wireless.md#testing-under-qemu) and the
[GPU for virtual machines](../services/vms.md#testing-the-gpu).

Firmware enumeration remains in the kernel. PCI and USB bus drivers publish their
own children through device-manager channels. A manifest's `bus` permission grants
that channel; ordinary drivers cannot publish arbitrary hardware resources.
The first register window of a PCI host bridge is ECAM configuration space on both
supported QEMU machines. The PC target uses q35.

PciBus sizes each function's memory BARs with memory decoding disabled, which leaves
the function's ranges unreachable while it runs. A function with a BAR containing the
start of a register range the device table gives another device, such as
`firmware:framebuffer`, which the kernel console and FirmwareFb write to without
coordinating with PciBus, must keep decoding instead. On a Ryzen 5 Pro 3500U, a
kernel console write during sizing of the integrated GPU left the writing processor
unresponsive, and the next TLB shootdown timed out waiting for it; QEMU does not
reproduce this. PciBus publishes that BAR empty, since its size cannot be read
without moving it, and sizes the function's other memory BARs one at a time with
decoding left on, the high half of a 64-bit BAR first. A 32-bit BAR briefly decodes
the top of the 32-bit space while it is probed. `claimedFunctions` and
`sizeClaimedBaseAddresses` in [pcibus.cpp](pcibus/pcibus.cpp) find the owning BAR by
reading BARs only and size the rest; this is how the [AMD GPU driver](amdgpu/README.md)
reaches its register BAR.

Firmware-assigned BARs keep their addresses. PciBus assigns the ones firmware left
zero once every function is sized, so it knows each range in use, largest first:

- On the root bus, from a host-bridge window, never below 1 MB, where firmware
  describes the legacy VGA and BIOS ranges.
- Behind bridges, inside the innermost bridge's non-prefetchable memory window if it
  is open. If every bridge on the way is closed, PciBus opens them all onto a
  1 MB-aligned range of a host window and enables their memory forwarding and bus
  mastering. A function behind a mix of open and closed bridges is published without
  the register, with a warning.

The HP EliteBook 745 G6's firmware leaves the Wi-Fi card's BAR unassigned. When
firmware numbers no bus, as QEMU's virt board's does not, PciBus numbers them itself,
depth first so the buses behind each bridge are contiguous. Bridges firmware numbered
are never renumbered. The aarch64 hardware set puts its NVMe system disk behind a
PCIe root port to test numbering and opening.

PciBus puts Access Control Services (ACS) in force wherever a function offers it:
source validation, request and completion redirect and upstream forwarding, which send
requests between peers up to the root complex, where the IOMMU is, and translation
blocking, since no device is allowed address translation services. It then forms
isolation groups as Linux forms its IOMMU groups ([groups.h](pcibus/groups.h)) and
publishes each function's group. Functions in one group can reach one another's
registers without passing an IOMMU, so a driver can make its device write those of
another function in its group. The Device Manager logs the groups of more than one
function once the bus has published everything. Waking from suspend puts ACS in force
again. The host test `PCI isolation groups` checks the grouping against the groups
Linux formed on the HP EliteBook 745 G6, from the registers `lspci` decoded there.

There is no PCI rescan or legacy USB- or IDE-controller support. A driver whose
program ends has its devices offered again; see [When a driver ends](#when-a-driver-ends). Beyond [suspend and resume](#suspend-and-resume), power
management is limited to powering down functions with no driver (see
[Devices with no driver](#devices-with-no-driver)) and what individual drivers
describe, such as NVMe's autonomous power states and the disks' standby when the
machine stops.

### Devices with no driver

After the rescan, when every installed driver has been offered every device, the
manager asks each still-unbound device's bus to power it down (`idleChild` in
[device.capnp](../services/devicemanager/device.capnp)). A device published later
is asked once the pass that offered it is done. Before offering a powered-down
device to a driver installed later, the manager asks its bus to bring it back
(`wakeChild`). One info line lists what was powered down. Buses other than PciBus
answer `kNotFound` and leave their children as they are.

PciBus powers down only network (02), multimedia (04), communication (07),
wireless (0d) and processing accelerator (12) functions, and USB (0c:03) and IPMI
(0c:07) controllers: classes whose functions only a driver of their own uses. Linux
puts the Dell XPS 13 DX13260's NPU, an accelerator, in D3 where it has no driver
because in D0 it keeps the processor package out of its idle states. Bridges, host and system
functions, storage, displays, and the platform's own controllers are never
touched. An ISA bridge reaches the embedded controller, and an SMBus controller or
security processor may serve firmware. A function without the power management
capability is left in D0. PciBus saves the function's 64-byte header, writes D3hot
to the capability's control register, waits the 10 ms the specification requires,
and checks the state took. Waking writes D0, waits again, and restores the saved
header, command register last, unless the function reports No_Soft_Reset.

On the HP EliteBook 745 G6 these are the Realtek Ethernet's four companion
functions (two UARTs, IPMI and EHCI) and the Audio Coprocessor. The Wi-Fi card,
both HD audio functions and both USB controllers have drivers. A link whose
functions are all in D3hot can enter L1. The Realtek link's Ethernet function runs
in D0 with the chip's own ASPM off while it has a link, and
[sleeps](#sleeping-while-idle) in D3hot without one, so that link can rest only
while no cable is plugged in.

Test runs in the hardware device sets on both architectures power down QEMU's
e1000e network function, which is there because it has no driver; the virtio sets'
network device has one. The suite never runs the wake path, since no driver is
installed after the rescan. It was exercised once by idling, waking and idling the
x86-64 function in one temporary build (2026-10-01).

### Sleeping while idle

A driver can put its own function in D3hot while it has no use for it, and have it
back when the function asks. PciBus publishes every function but a bridge with a
channel of its own speaking [PciFunction](pci.capnp), which the manager hands the
driver as bind's `transport`. The driver stops its device and arms what should wake
it, then calls `sleep`. PciBus saves the function's header, clears its PME_Status,
sets PME_En and moves it to D3hot, then reads PME_Status once a second, with a
quarter second of slack for the timer, rather than taking the root port's PME
interrupt: PME_Status is set whether or not the message reaches anything. Once it is
set, or the driver calls `wake`, PciBus writes D0 with PME_En clear, waits the 10 ms,
restores the header as waking an idled function does, clears the PME Status the
message left in a root port above it, and answers the sleep. A function that cannot
signal a PME from D3hot is refused with `kNoCall`.

The driver wakes its function before a suspend; one asleep anyway when the machine
wakes from S3 has its sleep ended, since the power was removed. A driver started
again after one that left its function asleep calls `wake` before touching it.

[Rtl8168](ethernet.md#sleeping-without-a-link) is the one driver that sleeps. QEMU's
devices cannot signal a PME from D3hot, so the suite does not reach the sleep.

### Resetting a function

A driver whose device starts only from a reset calls `PciFunction.reset`, which does PCI
Express's function level reset: of that function alone, whatever else is on its card. PciBus
saves what it saves for a suspend ([Restoring PCI functions](#restoring-pci-functions)), keeps the
function from making requests, waits up to a second for those it has made, starts the reset, and
asks the function nothing for 100 ms. Once it answers, its device control register is written
again, without which some functions stay in reset, and its header and PCI Express controls are
put back. Its message interrupts stay off until the driver programs them again. A function
without such a reset is refused with `kNoCall`. [The Bluetooth half of a Mac's wireless
card](bluetooth.md#the-broadcom-transport) is started this way, and the suite resets the
[Mac model](../tools/macmodel/README.md#the-pcie-device)'s device.

## Suspend and resume

Suspending to RAM removes power from every device; suspending to idle, the way machines
such as the Dell XPS 13 DX13260 sleep, keeps it on, and `DeviceProvider.suspend`'s
`idle` says which. [services/power.md](../services/power.md#suspending) has the
sequence. The Device Manager sends `DeviceProvider.suspend` to every bound
device one at a time, children before their buses and devices before their
[suppliers](#starting-devices), and `DeviceProvider.resume` after waking to each as
soon as its bus and supplier have resumed, alongside the others. The contract is in
[device.capnp](../services/devicemanager/device.capnp): suspend finishes or holds the
work in progress, stops the device's DMA and interrupts and keeps what resume needs;
until resume, requests are held, not failed; resume brings the device back to how
suspend left it and lets the held work through. The default answer, `kNotFound`, says
the driver cannot bring its device back, and refuses the suspend for the whole
machine. A driver that cannot bring its device back from RAM may still accept a suspend
to idle, saying that the device [must keep its power](#suspending-to-idle): FirmwareFb
does. A resume that fails is logged and counted in the suspend's reply, and the
suite's suspend tests fail on it; see
[services/power.md](../services/power.md#suspending).

### Suspending to idle

A suspend to idle leaves the power on, so whether a device rests is its driver's and
its bus's doing. A driver that would refuse a suspend to RAM answers `keepsPower`,
as IntelGpu, AppleDcp and FirmwareFb do. Every other driver's resume brings its device back
from having lost its power, so PciBus, which the manager asks after all of them, puts
their functions in D3hot. One that is armed to wake the machine is already there. A
function left in D0 can keep the processor package out of its deep idle states.
Resuming returns them to D0, restores their configuration as below, and then their
drivers are asked. `suspendd3=0` on the boot command line leaves them in D0. The log
names the functions moved, and then every function that has the capability and is not in
D3hot as the machine sleeps.

The bridges above them stay in D0, and nothing runs the devices' ACPI power methods
or turns their power resources off, which D3cold needs.

In the hardware device set on x86-64, a run with `sleep=idle` puts the NVMe controller
the system volume is on in D3hot at each suspend. The virtio set's functions have no
power management capability, so it moves none; a virtio device behind a root port,
which has one, was tried once and came back (2026-12-06). On the XPS 13 DX13260 seven
functions rest this way and the machine wakes, the SSD and Wi-Fi among them, with its
package in C10 in most sleeps ([xps13-proposal.md](xps13-proposal.md#sleep)).

### Restoring PCI functions

PciBus keeps every bridge's and published function's 64-byte header and the control
registers of its PCI Express capability, after the drivers behind it have suspended,
and on resume writes back whatever differs, bridges first and each command register
last, then puts the functions it had powered down for having no driver back in D3hot.
Nothing beyond the header is restored, so a driver programs again what it wrote there
itself: every PCI driver here programs its message interrupt again with the address and
data it was given, since the MSI-X table is in a register window and a reset clears
the MSI capability; HDA writes its snooping or traffic class byte again.

| Driver | Suspend | Resume |
|---|---|---|
| Virtio block, entropy, GPU, sound, network | Holds new requests, waits for the device's, resets it | Runs bind's setup again over the same memory. The GPU creates its scanout resource and sends the whole frame; sound sets each stream's parameters and starts it again if it was playing or recording |
| Virtio keyboard and pointer | Resets the device | Runs bind's setup again with every event buffer offered |
| Virtio console | Resets the device | Lays its queues out again; the device adds its ports afresh, and the reads and writes that were waiting carry on |
| NVMe | Holds new commands, sends the shutdown notification | Enables the controller and creates its queues, as after any shutdown, then autonomous power states |
| AHCI | Takes every port's lock and stops the ports | Resets the controller and starts every port again |
| ATA disk | Holds commands, flushes the cache and spins the disk down | Lets them through; the first is given a spun-down disk's time |
| RAM disk | Nothing | Nothing |
| xHCI | Holds transfers and commands, waits out those under way, resumes the devices it had [selectively suspended](#selective-suspend), arms the devices that should [wake the machine](#waking-the-machine), suspends every root port with a device on it, arms the empty ones to wake the machine when something is plugged in, halts | Resets the controller over the same memory and waits, up to 2 s, for each port that had a device to show one again, since a SuperSpeed link trains again from the start; a link that failed to train is warm reset. Then addresses and configures each device again on a new slot, hubs first, and queues again the interrupt polls class drivers were waiting on. A device that is gone, or a different one, is removed |
| USB storage | Takes the command lock, synchronizes the cache | Waits for the unit attention to pass |
| USB keyboard and pointer | Releases what is held; a keyboard asks to [wake the machine](#waking-the-machine), a pointer not to | Sets report protocol and the idle rate again, and a keyboard's [lights](#keyboard-lights) |
| i8042 | Takes the command lock, stops both ports, turns [multiplexing](#multiplexing) off, and lets the keyboard port run again if its keyboard should [wake the machine](#waking-the-machine) | Initializes the controller again, multiplexing as before |
| PS/2 keyboard and mouse | Releases what is held; a keyboard asks to [wake the machine](#waking-the-machine), a mouse not to | Resets and configures the device again, and a keyboard's [lights](#keyboard-lights). A key still down at the reset, as the one that woke the machine usually is, is released: the keyboard forgets it and sends no break code |
| Ethernet class | Takes back every buffer; frames being sent are dropped | Offers the receive buffers again and calls `opened` |
| RTL8168 | Stops the chip as `halt` does | Bind's initialization, then its rings through `opened` |
| Wi-Fi radio | Leaves the network, stopping the radio, and holds scans, joins and leaves until resume | iwm clears its retry timeout and programs its message interrupt again; the held calls run, and the wireless service joins again, as after losing a network |
| HDA | Takes the control lock, stops its streams; queued periods are dropped as played, and a submission arriving meanwhile keeps its buffer and waits for waking | Resets the controller with its command rings from their first entry, waits for the codec to ask for an address, discovers and routes it again, configures the stream and starts it if it was playing |
| IntelAudio | As HDA, taking the DSP's path down, then closes the display's codec, hibernates the amplifiers, powers the DSP down with its context saved and powers the SoundWire link down, unless its clock stopped and it is down already | Replies at once; in its own task, resets the controller, brings the link and bus up again, checks the codec, booting it only if it reset, boots the DSP, and wakes the amplifiers, booting any that lost their firmware, then configures the stream and the DSP's path and starts it if it was playing, to a monitor once the display's driver powers its codec; see [intelaudio/README.md](intelaudio/README.md#suspending) |
| USB sound | Takes the change lock and stops its streams, with what was under way counted as played | Sets the device up again, as it may have lost its power, and starts the streams that ran |
| AMD GPIO | Keeps every pin's register | Writes them back |
| AMD MP2 | Takes the transfer lock | Enables again each bus it had enabled |
| Intel GPIO | Nothing | Sets up again each claimed pin firmware did not lock, clears every group's status and writes its interrupt enables back |
| LPSS I2C | Takes the transfer lock and disables the controller | Brings the function to D0, resets it and programs the master again |
| HID over I2C | Puts the device to sleep | Powers it on and resets it |
| TPM | Sends TPM2_Shutdown(STATE) and holds commands | Lets them through and sends TPM2_Startup(CLEAR); see [tpm.md](tpm.md#what-the-driver-does-itself) |
| Bluetooth | Asks a PCIe controller to sleep; a serial or USB controller is left as it is | Brings a USB controller up again, and a PCIe controller that did not come back; see [bluetooth.md](bluetooth.md#one-driver-every-controller) |
| HID touchpad and touchscreen | Nothing | Selects the input mode again |
| AmdGpu | Holds clients' work until the rings drain, blanks the pipe, records its configuration and switches the panel off as amdgpu does, then stops the engines | Loads the engines' firmware and starts the hubs, interrupts, rings and clients' VMIDs again, and lights the panel from nothing: the video BIOS's tables, link training, and the pipe's recorded configuration |
| IntelGpu | To idle only, refusing a suspend to RAM: darkens its outputs as blanking does; flushes gather their rectangles, and a buffer presented meanwhile is held | Lights them again with the whole frame, or the buffer held, unless blanked, and a monitor only if it is still there; see [intelgpu/README.md](intelgpu/README.md#suspending) |
| Firmware framebuffer, a Mac's display | Refuse | |

The firmware framebuffer refuses because waking leaves the display engine unprogrammed
and FirmwareFb knows only the framebuffer's memory. AmdGpu lights its panel again
through the video BIOS (see [amdgpu/README.md](amdgpu/README.md#suspend-and-resume)),
and refuses on a machine whose display it could not learn that way. Under QEMU every
resume runs, since QEMU resets every device on waking, and must succeed for the suite
to pass; on the hardware device set the suite forces the suspend past the framebuffer,
the only device it lets refuse. QEMU's HDA controller is in the device set only with
`--audio none --audio-device hda`, so HDA's resume runs under QEMU only then. With it,
the suite's suspend test keeps a stream playing as the machine sleeps, and checks that it
goes on after waking and that the next stream can start. VirtioSound does not carry a
playing stream across a suspend under QEMU 11.1.2, which returns the buffers it held
before its reset on the new queues, so the test leaves it out. On the
laptop a suspend to RAM wakes with the display, Ethernet, the PCI functions, sound and
Wi-Fi back.

## Waking the machine

A USB keyboard wakes a suspended machine, and so does plugging something into a USB
port; a mouse, touchpad or touchscreen does not, whether moved, clicked or touched. The laptop's PS/2
keyboard is left able to wake it, if its firmware does that. A USB device signals a remote wakeup for whatever it would report, and
nothing in USB or HID lets the host choose which reports, so a mouse cannot be woken
for clicks alone. Each answer to `DeviceProvider.suspend` says whether the device
should wake the machine, and the Device Manager passes the answers to the device's bus,
which is asked after its children ([device.capnp](../services/devicemanager/device.capnp)):

- HidPointer answers `never`, unless its pointer is one a keyboard's keys move, when it
  answers `indifferent`: a relative pointer on a USB interface that declares no boot
  protocol (`boot` in [`HidDevice.describe`](hid.capnp)). Keyboard firmware puts the pointer
  its mouse keys move on such an interface, as QMK, which Keychron's keyboards run, does
  beside the media keys. A mouse declares itself a boot mouse so that firmware can use it,
  and so does a wireless receiver's. A device with a keyboard and a mouse that does not
  would wake the machine when the mouse moves. The rule is `keysMovePointer` in
  [hid/wake.h](hid/wake.h).
- HidKeyboard answers `wake`, unless its interface's report descriptor also has a digitizer
  application, or a mouse or pointer application that keys do not move by that rule, when
  it answers `never`. For consumer controls without a keyboard it answers `indifferent`.
  HidTouchpad and HidTouchscreen answer `never`. Ps2Keyboard answers `wake` and Ps2Mouse
  `never`.
- UsbHid passes on the answer of its children, the functions of its interface.
- xHCI arms each device with an interface that answered `wake` and none that answered
  `never`, since a device's interfaces share one remote wakeup: a receiver presenting a
  keyboard and a mouse is not armed, even with only a keyboard paired, and a keyboard with
  mouse keys is. It sends
  `SET_FEATURE(DEVICE_REMOTE_WAKEUP)` to the device and to each hub between it and its
  root port. Every device's endpoints are then stopped and every root port with a device
  on it suspended (U3), and the controller is halted 10 ms after the ports say they are
  there and told to save its state, as Linux does it. An armed device's wakeup signal
  moves its port to Resume, which the halted controller reports as a PME. On the XPS 13
  DX13260 the 10 ms seem to matter to how deeply the processor package sleeps
  ([xps13-proposal.md](xps13-proposal.md#sleep)). It skips a device or
  hub whose configuration does not offer remote wakeup, and any SuperSpeed link, which
  signals a function wake differently. A wakeup signaled before the controller halts is
  lost, and the machine sleeps until something else wakes it. Every root port with
  nothing on it is set to wake on a connection (PORTSC's Wake on Connect Enable), so
  that plugging in a keyboard, or a hub or dock with one, wakes the machine, which a
  keyboard plugged in while it slept could not do otherwise, having never been told it
  may. A device plugged into a hub that was there already does not wake it, and nor does
  unplugging one. xHCI answers `wake` whenever it armed a port or a device.
- I8042 stops both ports, then lets the keyboard port run again, its clock and interrupt
  on, if the keyboard answered `wake`, and answers `wake` itself. That is how Linux
  leaves the controller for firmware, which restores the configuration firmware had. A
  laptop's 8042 is usually its embedded controller, which may wake the machine for a
  key the port would have reported with nothing to arm: the HP EliteBook 745 G6's
  keyboard (`KBC0`) has no `_PRW`, and its lid, which wakes the machine, has none
  either. The auxiliary port stays stopped, so that a pointing stick or touchpad cannot
  wake it. Nothing arms a keyboard's own `_PRW` where the namespace gives one, since the
  ACPI service arms only PCI functions besides the lid and buttons.
- PciBus clears PME_Status on each function that answered `wake`, sets PME_En and
  moves it to D3hot, where it can also signal from D3cold, as it will be once power is
  removed; on resume it clears both bits and returns the function to D0 if the machine
  did not sleep.
- The Device Manager hands each PCI function both it and its bus answered `wake` for to
  `Acpi.suspend`, which arms the general purpose event of the function's namespace
  device, or of the nearest bridge above it that has one
  ([acpi.md](../services/acpi/acpi.md#suspending)).

Waking resets the controller, so the keypress that woke the machine is not reported,
and the remote wakeup feature goes with the devices' reset. Other transports answer
nothing, and their keyboards do not wake the machine: HID over I2C and Bluetooth.
Whether firmware keeps a USB port powered through S3 is the firmware's choice, and may
be a setup option. On the HP EliteBook 745 G6 it is: both xHCI controllers' `_PRW`
offer S3 only when the firmware's `USWE` field is 1, and otherwise the ACPI service
logs that the controller cannot wake the machine.

The suite does not run this: x86-64's device sets have no USB keyboard, and the virt
board cannot suspend. It was run once under QEMU 11.1.3 with `usb-kbd` and `usb-tablet`
added to x86-64's virtio set (2026-11-17): xHCI armed the keyboard and suspended its
port, and PciBus declined, since QEMU's xHCI cannot signal a PME from D3. With PciBus
made to arm it anyway, the function reached `Acpi.suspend`, which found no `_PRW` for
it or the host bridge in QEMU's namespace, and everything resumed. QEMU's xHCI moves a
suspended port to Resume on a keypress but never wakes the guest. On 2026-12-21, under QEMU 11.0.3, a `usb-redir` device on x86-64's
virtio set presented a QMK keyboard's interfaces with mouse keys, from a usbredir
server written for the run, and `useSuspend` armed it. `usb-redir` clears the remote
wakeup bit from configuration descriptors unless given `suppress-remote-wake=off`.

## Keyboard lights

The compositor follows Caps Lock for the seat ([Keyboard text](../services/windows.md#keyboard-text)),
so it lights the keyboards: it calls [`Keyboard.setLights`](keyboard.capnp) on every keyboard when
Caps Lock turns over, and on a keyboard it opens while Caps Lock is on. Each driver keeps what it
was last told and lights the keyboard again when the keyboard comes back with its lights out.
Nothing follows Num Lock or Scroll Lock, so their lights stay out.

| Keyboard | How it is lit | Lit again |
|---|---|---|
| HID: USB, I2C and Bluetooth | `HidKeyboard` finds the Caps Lock usage on the LED page among the descriptor's output fields and sends that output report, its other lights out, through [`HidDevice.setOutput`](hid.capnp): USB's interrupt OUT endpoint, or Set_Report over its control endpoint where the interface has none, Set_Report over I2C's command register, and a Report characteristic write over Bluetooth | After a resume; Bluetooth's transport writes the last report again each time the peer connects |
| PS/2 | `Ps2Keyboard` sends Set LEDs (0xed) and the lights byte, while the keyboard reports; the 8042 passes a key that arrives before the acknowledgement to the stream ([PS/2](#ps2)) | After the reset that waking and every setup begin with |
| Virtio | Not lit: the device is the host's keyboard, whose lights are its own | |

The `HID reports` host test checks the output report a boot keyboard and an identified one are
lit with. `useRegistryChannels` lights and puts out the one keyboard each device set has, which
QEMU accepts without showing anything: USB's under aarch64's `--hardware` set and PS/2's under
x86-64's. `useBluetooth` presses Caps Lock on the simulated Bluetooth keyboard and reads its light
from the keyboard, across a reconnection
([Testing under QEMU](bluetooth.md#testing-under-qemu)). No real keyboard has been checked yet.

## Authority and binding

The kernel gives the Loader a System handle with all rights. The Loader grants
manifest-selected subsets to services through `kAuxSystem`, including transfer
but excluding duplication. Physical pageset creation, wired interrupt claims, device
creation and whole-space I/O port grants each require their corresponding System
right; the Device Manager holds the first three. Even with its right, a physical
pageset may not cover RAM the kernel uses: memory its allocator manages, or what it
reserved for itself at boot, such as its own image, the page database and the boot
archive, or the firmware's
[runtime services](../kernel/boot.md#runtime-services), which the kernel calls on the PC.
`pagesetCreatePhysical` refuses such a range with `kAccessDenied`. It accepts the
other holes in the memory map, such as device registers and memory firmware keeps
for itself, and RAM disks and the devicetree, the parts of RAM the kernel publishes as
devices.

A driver normally needs no System right: the handles bind brings, its device handle
among them, cover what it does. A few declare one. amdgpu holds `physical-memory` for
the frame buffer carve-out, whose address it reads from the GPU's own registers, so
the Device Manager cannot describe it, and IntelGpu holds it for the firmware's
OpRegion and its surfaces in stolen memory, found the same way. Tpm and VirtioEntropy
hold `seed-random`, to add what their devices give to the kernel's generator
([kernel/random.md](../kernel/random.md)). The ACPI service holds `physical-memory` and
`io-ports` for the reasons [below](#io-ports), and
[two more](../services/acpi/acpi.md#how-the-service-is-reached). The Devicetree service
holds `physical-memory` for the registers of
[power domains](../services/devicetree/devicetree.md#power-domains).
The manifest records startup grants; subsequent handle transfer can delegate them.
See [manifest.h](../services/loader/manifest.h) for accepted keys and validation.
Input, audio and display drivers also declare a `priority`, which the Loader applies
itself; see [Priority](../kernel/scheduling.md#who-runs-above-normal).

Opening a bound device is a grant too. A program reaches a device through
`DeviceRegistry.open` only if its manifest declares the device's class as a scope of
`devices`, such as `devices:block` for the Volumes service or `devices:firmware` for
the drivers that call ACPI methods through `firmware/0`
([firmware.cpp](firmware/firmware.cpp)), `devices:gpio` for I2cHid, which claims its
device's interrupt pin from a GPIO controller ([i2c.md](i2c.md#gpio-interrupts)), or
`devices:display-audio` for IntelAudio, whose monitors' codec the display's driver powers
([intelgpu/README.md](intelgpu/README.md#a-monitors-sound)). A driver needs no such grant for the device
it was bound to, which arrives with `DriverProvider.bind`. See
[Declared use](../library/loader.md#declared-use).

`DriverProvider.bind` receives the device description and handles and returns a
`DeviceProvider` channel. A pageset can begin before the device's registers: drivers
must apply `registerOffset`. Additional windows are requested by index. A PCI
function's BAR indices remain stable, including empty BARs.

`DeviceProvider.connect` creates a class-interface connection for each caller, and names the
caller as the Loader named it to the Device Manager: its session, its program and the `devices`
scopes it declared, for a driver that limits or stops serving each program, as the AMD GPU driver
does. It also passes the caller's process on, for a driver to charge the memory it allocates for
the connection to ([charging a service's clients](../kernel/memory/memory.md#charging-a-services-clients)).
The Device Registry lists and opens names such as `block/0` and `entropy/0`.
A class interface is one Cap'n Proto interface per channel. See
[devicemanager.capnp](../services/devicemanager/device.capnp).

A bound device can present more than its manifest's `class`. The manifest lists the
other classes its devices may have under `presents`, and `bind` answers with those
this device has; each gets a name of its own, so a display with an accelerator is both
`display/0` and `gpu/0` (see [GPU devices](gpu.md#gpu-devices)). Both names reach the
one `DeviceProvider`, whose `connect` is told the class of the name the caller opened,
and they are withdrawn together. Lifecycle calls, such as `suspend`, go to the device
once, whatever its names. Callers need the scope of the class they open, so a program
can be given the GPU without the display.

A bus can also serve a class for a device it publishes, whatever driver binds that
device, or with none bound: `DeviceManager.publish` names the classes under `presents`,
each one its manifest's `presents` must list, and each gets a name of its own while the
device is published and the bus bound. Opening it reaches the bus's `DeviceProvider`,
whose `connect` is told the class and the device's identity as `child`. The HID
transports present `hid` for each function they publish, so a program reaches a HID
device beside its class driver ([HID devices for programs](i2c.md#programs)).

## Interrupts

Interrupt objects are waitable through ports. Wired interrupts mask the line in the
ISR and queue a deferred call. The deferred call signals the object at dispatch
level; the driver services the device and calls `interruptAck` to unmask it.

Preserve these rules when changing interrupt handling:

- Do not signal an object directly from a device ISR: its locks are at a lower IRQL.
- Mask a level-triggered line before the architecture stub sends end-of-interrupt.
- Clear the device's interrupt source before acknowledging the kernel object.
- Read the device's work after acknowledging the kernel object (below).
- Remove the handler during teardown and synchronize with dispatch already in flight.
- Keep ISR/deferred-call state valid independently of an interrupt object's lifetime.

Per-line arrival counts and deferred calls outlive individual objects. Deferred
work looks up the live object under a registry lock shared with destruction.
Interrupt counts preserve arrivals while a driver handles earlier work.

### Wired lines

A device's wired line comes from its description. An ACPI device's `_CRS` names one. A PCI
function without MSI or MSI-X raises an interrupt pin instead, which
[PciBus](pcibus/pcibus.cpp) has the [ACPI service](../services/acpi/acpi.md#pci-functions)
route through the namespace's `_PRT`, and publishes as the function's interrupt, logging the
route. A function with message interrupts is published without its pin's line, since its
driver allocates messages and a line claimed for it would only keep a function sharing the
line from having it, and so are functions on a bus a devicetree describes. On the Dell XPS
13 DX13260 the LPSS I2C controllers are such functions: 00:19.1 raises INTB on line 21,
level-triggered and active low.

The kernel gives a line to one object, so to one process. The Device Manager claims it at a
device's first offer. When the driver offered a device already holds the line through
another device it took and still has bound, the device is offered with the line's number in
`Device.interruptNumber` and no handle, and the driver serves both from the handle it has:
every GPIO community of the XPS 13's processor raises line 14, and
[IntelGpio](intelgpio/intelgpio.cpp) serves every community on a line from one pump. A line
another driver holds is not shared: the device is offered with neither, a warning names the
line, and its driver polls or declines.

A device can have several lines. `bind` carries the first, and its driver asks for the others by
their place (`DeviceManager.interrupt`, [device.capnp](../services/devicemanager/device.capnp)).

### Acknowledging

`interruptAck` discards every arrival counted so far, including any for work the
driver has not read yet. An observer does not consume the count, so without that the
driver would be woken again for arrivals it has already handled. It follows that a
driver's pump has to go in this order:

1. Quiet the device's interrupt source: the status register a level-triggered device
   keeps asserting until it is cleared. A message-only device has none to clear.
2. Acknowledge the kernel object.
3. Read the work: drain completion queues and rings, read latched event status, and
   re-arm whatever the device needs re-armed before it sends another message.

Work posted after step 2 sends a message or asserts the line, and that arrival is
counted and wakes the pump again, which finds the work or finds it already taken. Work
read before step 2 can be lost: a message interrupt is edge-like and is not sent again
for work the device has already posted, so a completion that lands between the read
and the acknowledgement waits for an unrelated interrupt. Clearing the source first
keeps a still-asserted wired line from re-entering the moment it is unmasked.

A thread that keeps one binding on its interrupt makes it with `kWaitEdge`
([signals.md](../kernel/object/signals.md#bindings)). A level binding is offered again as
its packet is taken, before the driver has acknowledged, so each arrival would run the pump
twice. An edge binding reports nothing for an arrival that came before it was made, and
nothing after that until the count is cleared, so such a thread acknowledges once after
binding, as [Iwm](wireless/iwm/iwm.cpp) does.

A device whose status is also its work, and that may or may not send another message
for a source that sets again before it is cleared, reads that status once more after
acknowledging. [Ahci](ahci/ahci.cpp) loops until the controller's status reads clear;
[VirtioGpu](virtiogpu/virtiogpu.cpp) reads its status again for a configuration change.
[Xhci](xhci/xhci.cpp) keeps its own order around the event handler busy flag, below.

### When it arrived

The handler notes when a line's first arrival since its last acknowledgement was taken,
and `interruptAck` returns it (`InterruptRef::acknowledge` in
[interrupt.h](../user-include/base/interrupt.h)): when the device asked, on the monotonic
clock, or zero if nothing arrived. Input drivers stamp their events with it, which is
where [input to photon](../library/trace.md#input-to-photon) is measured from. A driver
that reads its work after acknowledging stamps what it reads with that time, as the virtio
keyboard and pointer do; one that drains before acknowledging gives what the drain took the
time the acknowledgement returns, as [I8042](i8042/i8042.cpp) does for each byte and
[Xhci](xhci/xhci.cpp) for each transfer its event drain completes, which `UsbDevice.transfer`
answers with. A class driver behind a bus stamps with the bus driver's time: the PS/2
drivers with each byte's, and the HID class drivers with the time their transport gave
each report (`HidReport.time` in [hid.capnp](hid.capnp)), which for USB is its transfer's.
HID over I2C, behind the GPIO and I2C drivers, times a report when its read finishes, so
its time includes those transfers.

`interruptCreateMessage` allocates a message interrupt through the driver's device
handle and returns the address/data pair to program into the device. The driver
names the processor it is delivered to, or passes `kAnyProcessor` for the one the
call runs on, which is what every driver but NVMe does. PCI helpers enable memory
decoding and bus mastering and configure MSI-X, one vector or several, with MSI
fallback. Virtio drivers program message interrupts after transport reset. Drivers
do not need architecture-specific MSI addresses.

x86-64 provides wired lines and message vectors. AArch64 supports GICv3 ITS and
GICv2m message delivery; the devicetree selects the controller. See the
[aarch64 notes](../kernel/arch/aarch64/README.md) for their mapping.

## Devices

The device handle `DriverProvider.bind` passes as `access` is the kernel's record of
one device, which the Device Manager creates with `deviceCreate` from what only it
knows: the device's PCI requester, if it is a PCI function, and the I/O port runs
firmware says it decodes. It is the authority for these requests, each limited to
that device:

| Request | Call | Limited to |
|---|---|---|
| Memory the device reads and writes | `deviceAllocate`, `deviceUnmap` | Memory allocated for this device, reported by device address |
| Memory another device was allocated | `deviceMap`, `deviceUnmap` | Memory the driver holds a handle to that reads and writes |
| Dropping what the device's own MMU has cached | `deviceInvalidate` | A device that takes the processors' invalidations, a Mac's GPU |
| Message interrupts | `interruptCreateMessage` | The device's own requester |
| I/O ports | `deviceGrantPorts` | The device's port runs |

See [device.h](../common-include/base/system/device.h) for the calls and
[device.h](../user-include/base/device.h) for the wrapper drivers use.

The handle is shaped for an IOMMU: drivers see only device addresses, and the
requester the kernel holds selects the device's translation. Where the kernel drives
one in front of the requester, an AMD-Vi or VT-d unit on the PC, a Mac's DART or the SMMUv3
of QEMU's virt board run with `--iommu`, `deviceAllocate` enters the memory in the requester's
translation at addresses of its own, `deviceUnmap` removes it and waits for the unit
before the pages can be freed, and the device reaches that memory and nothing else.
The PC's units also remap the requester's interrupts: `interruptCreateMessage` returns
an entry in the unit's table rather than a processor and vector, and the device raises
only interrupts created for it. `objectInfo` on the handle says whether the device is
translated. Elsewhere a device address is the physical address, so the handle bounds
what a driver can ask the kernel for, not what the device can reach once programmed. [kernel/iommu.md](../kernel/iommu.md) describes
the translations.

Once the rescan has offered every device to every installed driver, and after each
binding pass from then on, the Device Manager names in one info line the devices bound
since that no IOMMU confines, among those that can reach memory: PCI functions, and
devices whose driver was given a DMA pool (`reportUnconfined` in
[devicemanager.cpp](../services/devicemanager/devicemanager.cpp)). That leaves out what
a bus such as USB or AHCI publishes, whose controller does the DMA.

A bus driver chooses its children's requesters when it publishes them, and the
Device Manager accepts one only from a bus whose configuration window decodes it: on
the bus's PCI segment, and on a bus number within its window at a megabyte per bus.
In practice only PciBus publishes any. A bus is otherwise trusted for what it
publishes, including its children's register windows and ports.

## Register mappings and DMA

Non-RAM register windows can use device cache attributes. Memory covered by the
kernel's write-back direct map cannot use conflicting cache types. The pageset's
`directMapped()` property controls this; a physical pageset can still represent
RAM, as the boot archive and device table do. Copy-on-write also requires direct-
mapped memory because copying uses the direct map.

A driver lending part of a window to another process, such as VirtioGpu's host-
visible aperture or amdgpu's VRAM, makes it with `pagesetCreateView`: a view of part
of a physical pageset it already holds, fixed to one cache mode, which it can revoke
before the range is reused. Revoking it also revokes any view the borrower made of it.
No System right is involved, since the view cannot reach past the pageset it was made
from.

The Device Manager allocates a contiguous DMA pool per device through the device
handle, below 4 GB where the machine has memory there. The manifest `dma` field
selects its size: absent means 256 KB, zero means no pool, and nonzero values must be
page-sized powers of two up to 4 MB. Drivers suballocate the pool, adding offsets to
`dmaAddress`. Allocation supports an address limit, but not arbitrary alignment or
boundary constraints; individual drivers must lay out suballocations appropriately.

Memory a driver allocates for itself comes from `deviceAllocate`: one run of device
addresses with `kDeviceContiguous`, or scattered pages with one address each, sorted
so adjacent pages form runs. The Ethernet frame pool, VirtioGpu's framebuffer,
VirtioSound's payload, amdgpu's GTT buffers and the wireless layer's DMA arena are
allocated this way. The pages stay at their addresses until `deviceUnmap` or until the
device handle's last holder closes it, even if every handle to and mapping of the
pageset is gone, since the device may still be writing them; the kernel never
compresses, moves, discards or reclaims them. A driver unmaps memory only once the
device has stopped using it.

That lifetime is the device handle's, not the device's, so the Device Manager keeps a
duplicate of every handle it gives a driver. A driver that ends while its device is
still mastering leaves the memory in place until the device is known to have been
reset; see [When a driver ends](#when-a-driver-ends).

Ordinary caller pagesets are never given to devices. Block transfers copy through
driver-owned DMA memory and can return partial transfers according to buffer
capacity.

## Block buffers

A Block transfer names a buffer the driver lent the caller, by an id that means
something on that connection only, never a pageset the caller supplies.
`Block.allocate` creates the buffer, maps it in the driver once, and returns the
caller's handle to it without `kRevoke`; `release`, or the connection ending,
returns it. See [block.capnp](block.capnp) for the contract and limits, and
[block/buffers.h](block/buffers.h) for the table every Block driver keeps per
connection.

The driver creates the memory because it copies to and from it, on the one
executor thread that serves every caller and sometimes under the device's command
lock. A caller's own pageset could stall that copy indefinitely (a pager-backed
pageset whose pager never answers) or end the driver (a revocable one the caller
revokes). `objectInfo` would let a driver refuse both, since it reports a
pageset's source and whether it is revocable (see
[object.h](../common-include/base/system/object.h)), but a lent buffer also saves
each transfer a handle duplicate, a check and a map and unmap.

The Volumes service gives each partition channel a disk connection of its own: a
window onto the disk the driver serves (`Block.openWindow` in
[block.capnp](block.capnp)), whose bounds, block numbering and read-only flag
[block/window.h](block/window.h) applies, or for a claim a connection Volumes forwards
to. So a partition's holder holds that connection's buffers alone and closing the
channel returns them. A window opens windows only within itself, at most four, which close
with it; a file system opens one for its background transfers
([storage.md](../services/storage.md#block-cache-and-removable-media)). AtaDisk lends what Ahci allocates through
[AtaPort](ata.capnp), applying Block's limits per caller itself, since only the
controller copies.

## Reading segments

`Block.read` names up to 256 segments, each a run of blocks and where in the buffer it
goes, so a file system reads every run of a fragmented range in one call
([block.capnp](block.capnp)). Nvme sends all their commands at once. AtaDisk,
VirtioBlock, UsbStorage and RamDisk read them one after another through
[block/transfers.h](block/transfers.h), each through the code that serves a write.
`Block.write` names one run, since a file system writes runs it has just allocated.

### Measuring and checking a disk's reads

`tools/run.py test <arch> --headless --tests measureDiskReads --command-line measure=diskreads` reads 64
stretches of 1 MB from each disk, spread evenly from its first block to its last. It logs the CRC-32 of
each, to compare with another system's reading of the same blocks, and then how fast the disk gave them,
one call at a time, each for as much as the disk takes at once.

## Discarding blocks

`Block.discard` tells a device that ranges of blocks, up to 256 of them, hold nothing
the caller will read, so a solid-state device can stop preserving them; `Block.info`
reports whether a device accepts it. See [block.capnp](block.capnp) for the contract,
and [discards.h](block/discards.h) for the checking and packing the drivers share. desktopfs
discards the blocks it frees (see
[storage.md](../services/storage.md#discarding-free-blocks)), and sysinstall the
part of a system slot past the volume it writes.

Each driver puts as many of the call's ranges in one command as the command takes,
splitting a range longer than one entry allows, and answers how many blocks that
covered; the caller asks again for the rest.

| Driver | Discards with | Most per call |
|---|---|---|
| VirtioBlock | A discard request, when the device offers `VIRTIO_BLK_F_DISCARD` | The device's `max_discard_seg` segments of `max_discard_sectors` each |
| Nvme | Dataset Management with Deallocate, when Identify Controller's ONCS reports it | 256 ranges and 1 GB in all, so a command finishes well within the watchdog's five seconds |
| AtaDisk | DATA SET MANAGEMENT's TRIM function with one 512-byte list, on a 48-bit device whose IDENTIFY word 169 reports it | 64 entries of 65535 sectors |
| UsbStorage, RamDisk | Nothing: `kNoCall` | |

AtaDisk sends the non-queued command, as it does everything; the queued form is
unreliable on many drives. The Volumes service checks the ranges against the
partition and forwards them.

QEMU's writable volume drive is given `discard=unmap`, so a discard punches a hole
in `Data.img` and the range reads back as zeroes. Whether a discard reaches the host
file depends on the host file system; APFS does it.

## I/O ports

x86-64 has a separate I/O port space that cannot be memory-mapped, where the legacy
devices described in a PC's ACPI namespace live. `_CRS` I/O descriptors become the
`ports` list the ACPI service publishes, which the Device Manager records in the
device handle and also describes in the `Device` a driver is bound with.
`deviceGrantPorts` opens a range for the calling process if it lies within one of
those runs, and refuses it with `kAccessDenied` otherwise; [i8042](i8042/i8042.cpp)
is the driver that uses it.

The ACPI service instead holds the `io-ports` System right, and `ioPortsGrant` gives
it the whole space in one call. AML reaches ports through OperationRegions not known
until the containing method runs, and ACPICA has no callback announcing which ports a
method will access, so there is no narrower set to request. That service also holds
`physical-memory`, so the process running firmware-supplied bytecode has authority
over every hole in the memory map but the runtime services', including memory
firmware keeps for itself.

Enforcement is by the processor: each processor's task state segment carries an I/O
permission bitmap, and a thread switch opens the incoming process's ports and closes
the outgoing one's. A grant lasts for the life of the process and cannot be returned.
Ranges are not exclusive, so two processes granted the same ports can both use them,
as two pagesets over one physical page can. Neither call refuses ports the kernel
itself uses; a device's runs are bounded by what firmware describes for it.

aarch64 has no I/O space: no device node carries ports, and both calls return
`kNoCall` after checking the handle, right and range.

## Virtio and class protocols

`libvirtio.so` supplies modern MMIO and PCI transports and virtqueues. Legacy MMIO
is unsupported; QEMU runs with `virtio-mmio.force-legacy=false`. Device drivers
select the transport at bind time and otherwise share device logic.

Class schemas live beside this document: [Block](block.capnp), [Display](display.capnp),
[GPU](gpu.md), [Entropy](entropy.capnp), [Ethernet](ethernet.capnp),
[Wireless](wireless.capnp), [Bluetooth](bluetooth.capnp), [Audio output](audio.capnp),
[Keyboard](keyboard.capnp), [Pointer](pointer.capnp), [Touchpad](touchpad.capnp),
[Touchscreen](touchscreen.capnp), [GPIO](gpio.capnp), [TPM](tpm.capnp), [Camera](camera.capnp) and
[Sensors](sensors.capnp). [USB](usb.capnp), [ATA](ata.capnp), [PS/2](ps2.capnp), [I2C](i2c.capnp),
[HID](hid.capnp), [serial ports](serial.capnp) and [PCI functions](pci.capnp) are transports rather than classes: each is
what one driver gives the driver of a device it found. Small data travels in messages; bulk transfers use pagesets.
`Block.flush` supplies the durability barrier required by filesystem commits.

[VirtioConsole](virtioconsole/virtioconsole.cpp) is a bus for a console's named ports, as
QEMU's `virtio-serial` devices have them: it negotiates the multiport feature, learns each port's
name from the device's control messages, and publishes the port as `virtio-console:<name>` with a
SerialPort transport, so the driver for what is on it finds it by name. A port is opened toward
the device when its driver first reads or writes it. Ports with no name, such as a `virtconsole`,
are not published. The test runs' Bluetooth controller is on one; see
[Testing under QEMU](bluetooth.md#testing-under-qemu).

With `--graphics vulkan`, the [UTM graphics runtime](../tools/utm/README.md) on macOS and QEMU's
own on Linux ([gpu.md](gpu.md)) present a Venus-capable virtio-gpu PCI function on both guest
architectures. The 2D display
interface works on that function too. A negotiated function also presents
`gpu/0`, with native Venus contexts, blob resources and fenced submission, and the same
through `Display.accelerator` with direct blob scanout besides; see [GPU devices](gpu.md#gpu-devices).

RPC handles are named fields, or lists of them, transferred separately from payload
bytes. The schema field indicates presence; generated code verifies the transferred
kind, and generated fields own their handles (see
[carried.h](../user-include/base/rpc/carried.h)). A list's handles follow the fixed
fields in the list's order, up to `base::rpc::kMaxMessageHandles` a message
([desktop.capnp](../user-include/base/rpc/desktop.capnp)). A per-caller channel identifies a connection; it does not expose peer
credentials. The [server](../user-include/base/rpc/server.h) and
[client](../user-include/base/rpc/client.h) on a channel own it and close it when
destroyed, so dropping either releases that connection's handle; `close()` ends a
connection sooner, and `Client::take()` hands the channel back for a client made for
one call. A call can outlive the server's receive loop, in a handler suspended on other
work or a context kept to answer later, so a service drops a server only once
`finished()` and `idle()` both hold. `idle()` counts generated call contexts and their
handler frames, not one-way calls, so a service drops the contexts a gone caller left
waiting before it waits for `idle()`; a context whose server was destroyed anyway fails
to reply rather than reaching it.

## Device removal and USB

Bus publication returns a monotonic identity removable only through the publishing
bus channel. Children can include a transport and PCI requester ID. Class names are
not reused during a boot. Removal stops new opens, cancels driver work and withdraws
the public device; stale operations fail against detached state.

`DeviceRegistry.watch(class, generation)` returns complete membership snapshots.
A current generation waits for change; zero returns immediately. A slow consumer
can observe the latest state without receiving every intermediate transition.

Xhci drives every PCI or platform-MMIO controller it is offered, each with its own
DMA pool and one interrupter, up to 32 slots, 4 KB pages and 32/64-byte contexts.
Command, event and transfer rings enforce cycle and alignment rules. Transfers copy
through the controller's pool. Control, bulk and interrupt
transfers support short packets, stalls, endpoint reset and cancellation, and
isochronous IN endpoints are read as [streams](#streams).

A controller identified as `xhci:switched` runs only while something is plugged in. Its transport is a
[`UsbHostSwitch`](usb.capnp), which Xhci asks when to start it and when to stop, and it touches none of
the registers in between. Stopping removes every device, as if each was unplugged, and starting resets
the controller and scans its ports. The start of the system does not wait for what is on one.

A USB 3 link that fails, as one can while it trains with a device just plugged in, leaves its root port
empty to look at, and the device on neither that port nor the connector's USB 2 one. Xhci gives the port
a warm reset, which has the two try again, up to three times in a row.

The interrupt pump clears USBSTS.EINT and then IMAN.IP before draining events,
and acknowledges the kernel interrupt before clearing ERDP.EHB. EHB suppresses
new interrupts during servicing; releasing it before the kernel acknowledgement
could let that acknowledgement discard a notification for an unprocessed event.
The controller register ordering also follows the
[Linux xHCI interrupt handler](https://codebrowser.dev/linux/linux/drivers/usb/host/xhci-ring.c.html#3177).
Debug logging records endpoint transfer submissions and completions. Timeouts log
the expected TRB, request size, controller status and software event dequeue address.

Control and bulk transfers share a device-wide bounce buffer and lock, and time out
after five seconds, through one timer per controller that is disarmed while nothing is
under way, so a transfer that finished wakes nothing later. A timed-out transfer's
endpoint is stopped and its dequeue pointer moved past it before the lock is released,
since the controller still owns the abandoned TRBs and would otherwise run the next
transfer behind them, or complete it with their late event. A control request the device
stalls halts the default control endpoint in the controller, though not in the device
(USB 2.0, 8.5.3.4), so Xhci resets the endpoint and skips the request at once; a class
driver sees kNotReady and may go on. A stall on another endpoint halts it in the device
too, and is left for the class driver's `clearHalt`. Any other error that halts an
endpoint, such as a transaction error, halts it in the controller only, so Xhci resets the
endpoint and skips the transfer at once, which then fails with kUnexpected; the next
transfer on the endpoint runs. A waiting transfer that fails as [selective
suspend](#selective-suspend) stops its endpoint stays pending instead. The reset starts the controller's data toggle again at DATA0
and leaves the device's alone, as Linux's hard reset of an endpoint does, so a device whose
next packet carries DATA1 has it ignored as a repeat. Interrupt endpoints instead have a page of their own and a lock of
their own, and never time out: an interrupt IN stays pending until the device reports,
so a deadline would abandon a queued TRB the controller still owns, and a device-wide
lock would let one waiting endpoint block every other transfer to the same device. A
bulk IN transfer the class driver marks `patient` waits the same way, for a device that
sends when it has something, as a Bluetooth controller sends ACL data and a network
adapter frames: its endpoint is given a buffer and a lock of its own at its first patient
transfer, a page or that transfer's length if longer, up to 64 KB, and from then on moves
at most that much a transfer ([usb.capnp](usb.capnp)). Suspend leaves such a transfer
pending, and resume queues it again, as it does an interrupt poll. The Bluetooth driver's
USB transport and [UsbEthernet](ethernet.md#usb-adapters) ask for them; QEMU runs only
UsbEthernet's.

The driver performs standardized xHCI firmware ownership handoff and rejects a
controller that does not release ownership. A low- or full-speed device's control
packets are 8 to 64 bytes, and one larger than the controller expects is an error, so
the driver reads the first 8 bytes of its device descriptor, which fit any size, and
sets the size they give before reading the rest; QEMU's devices do not hold a host to
the size, so only real ones show it. Hub support covers USB 2 and SuperSpeed hubs,
nested routing and recursive disconnect within the xHCI depth limit.

Of a device's configurations, the driver reads up to eight and selects one as Linux does
when no driver of the device's own chooses (`usb_choose_configuration`): the first whose
first interface is not vendor-specific, passing over a first configuration that is only
Microsoft's RNDIS or ActiveSync when there are others, and otherwise the first. Linux's
check of the configuration's power against the port's budget is left out. A Realtek
RTL8153 adapter's vendor configuration comes first and its CDC Ethernet second, so it
runs CDC Ethernet, as it would on Linux without `r8152`; the parsing and the choice are
tested on the build machine ([configuration_test.cpp](xhci/configuration_test.cpp)). Every
interface starts in alternate setting 0 and is published by that setting's class. A class
driver selects another with `UsbDevice.selectAlternate`: the controller drops the old
setting's endpoints and adds the new one's in one Configure Endpoint command, then the
device is sent Set_Interface, as Linux's `usb_set_interface` orders them, and a transfer
pending on an old endpoint is stopped and ends with kCanceled, as Linux kills a URB left on
one. After a controller reset, resume selects the configuration again and then each
setting class drivers had chosen. A function spanning interfaces, as CDC's communication
and data interfaces do, is driven by binding one and reaching the other through
`UsbDevice.openInterface`, which refuses an interface another driver holds, as Linux's
`usb_driver_claim_interface` does. `UsbInterface.descriptors` carries the class- and
vendor-specific descriptors after the interface descriptor, such as CDC's functional
descriptors and the HID descriptor UsbHid reads its report descriptor's length from.

UsbStorage handles `usb-class:08:06:50` (SCSI transparent, Bulk-Only Transport),
publishes LUN 0 as Block, and validates command/status wrappers. It supports capacity,
read/write, write-protect detection and cache synchronization, with stall and reset
recovery. Requests are serialized and split into transfers of at most 64 KB.
UAS, CBI, other published LUNs and optical media are unsupported.

[UsbHid](usbhid/usbhid.cpp) is HID's USB transport. It takes every HID interface
(`usb-class:03:00:00`, and the boot keyboard's and mouse's `03:01:01` and `03:01:02`),
reads its report descriptor and the device's manufacturer and product strings, selects report
protocol, sends Set_Idle and reads reports from the interrupt endpoint. The strings, in the first
language string zero lists, are joined as Linux joins them, the product alone where it starts with
the manufacturer, for the name `HidDevice.describe` gives, which the compositor and Settings show a
mouse by. Each descriptor is read at its exact length, its header first. It publishes the interface as a HID device for each of its
functions, `<interface>/hid` for one, which the class driver for the function's collections binds,
as HID over I2C's are; see [HID devices](i2c.md#hid-devices).

Feature reports go through Get_Report and Set_Report. Output reports go to the interface's interrupt
OUT endpoint if it has one, as HID 1.11 (4.4) has it, and through Set_Report otherwise. QMK's
keyboard firmware, which Keychron's keyboards run, stalls Set_Report on the interface its
configuration programs use, so they reach it only through the endpoint.

The headless suite tests a USB disk at boot and removal/reinsertion through an
external hub. For manual attachment, `tools/run.py <mode> <arch> --usb` prints a
loopback QEMU monitor port and the relevant `device_add`/`device_del` commands.

### Streams

`UsbDevice.startStream` ([usb.capnp](usb.capnp)) keeps an isochronous or bulk IN endpoint reading,
for a device that sends at its own pace, as a [camera](camera.md) does. An isochronous packet not
read in its interval is gone, so the controller always has transfers queued: up to eight blocks of
them, 192 transfers at most, which is 24 ms of an endpoint polled every microframe. The driver copies
a finished block to one of the class driver's and queues its own again at once, so a class driver
that is slow loses blocks and is told how many, and never leaves the endpoint unread.

Each transfer has an event, which carries the length it moved, and only a block's last interrupts
where the controller can hold the others back (xHCI 1.0 on). A controller says nothing of an interval
it missed until the next transfer it runs, so an event also ends every transfer queued before it as
lost ([stream.h](xhci/stream.h), which the build machine tests). On a bulk endpoint a stall or an
error ends the stream. A stream also ends when the device goes, the interface's setting changes, the
machine suspends or the class driver ends.

An isochronous OUT endpoint has a stream to send on, as a [Bluetooth
controller](bluetooth.md#a-headsets-microphone) takes voice. The class driver fills a block and gives
it to `UsbDevice.sendBlock`, which answers once its packets have gone. The controller sends one an
interval and nothing in an interval with none queued.

### Selective suspend

Xhci suspends a USB 2 device that has been idle for two seconds, Linux's autosuspend
delay, while the rest of the bus runs (USB 2.0, 7.1.7.6 and 11.9), so that the
controller stops polling it. A device is idle once no transfer but a waiting one
(an interrupt poll or a patient transfer) has been under way or finished for that
long. It suspends only if every interface a driver holds allows it, through
[`UsbDevice.allowSuspend`](usb.capnp): an interface no driver has called for more
than `info`, or whose driver ended, allows it, so a device no driver takes, as the
laptop's fingerprint reader, suspends. A hub suspends as soon as the last device
behind it does, as Linux's do: awake, it would report a wakeup from behind it only at
its next status poll (see below), where suspended it passes the wakeup straight up.
A hub that wakes with devices behind it still suspended waits the two seconds. The code is `suspendDevice` and its neighbors in
[xhci.cpp](xhci/xhci.cpp).

- **Suspending.** A device with a waiting transfer pending, or a hub, is told it may
  signal a remote wakeup, and is not suspended if its configuration says it cannot.
  Each endpoint with a waiting transfer is stopped and pointed back at the transfer,
  since a controller may move past a stopped one (QEMU's does); a transfer the stop
  ends partway completes with what it moved. The stop can instead find the endpoint
  halted by an error, answering with a context state error: on the laptop, twice
  after waking from S3, the Bluetooth controller's event endpoint, a full-speed
  device's polled with split transactions through a hub, halted as it was stopped,
  the second time with a split transaction error. As Linux does, the endpoint is then
  reset, the device's data toggle is cleared with `ClearFeature(ENDPOINT_HALT)`, and
  the transfer stays pending with no error for the class driver. Then the port is suspended: a root
  port's link goes to U3, and a hub port is given `PORT_SUSPEND`.
- **Remote wakeup.** A root port whose device signals moves to Resume and reports a
  port status change. Xhci drives the resume for 40 ms, Linux's `USB_RESUME_TIMEOUT`
  (the specification's minimum is 20 ms), moves the link to U0, and gives the
  device 10 ms to recover. A hub times a port's resume itself. An awake hub reports
  the port through its status change endpoint, which the controller polls at the
  hub's interval, as rarely as every 256 ms for a high-speed hub. A suspended hub
  passes the wakeup upstream as its own, and has finished the port's resume when its
  own is over, so once the hub runs, Xhci reads each of its ports with a device
  suspended rather than wait for that poll, as Linux's `hub_activate` does. Either
  way the stopped endpoints are rung again and the waiting transfers go on, so a
  class driver sees only a late answer. With `Xhci=debug` in `log=`, each wake's line
  says when it was noticed and when the device ran again, on the monotonic clock in
  microseconds.
- **Resuming from the host's side.** Any other transfer or request resumes the device
  first, and every hub before it, the root port's resume driven as above and a hub
  port's by clearing `PORT_SUSPEND`. A waiting transfer started on a suspended
  device that was not told it may signal a wakeup resumes it too, and so does a
  driver withdrawing its permission, whose `allowSuspend` answers once the device
  runs.
- **Failure.** A device that will not suspend stays awake and is not asked again. One
  that will not resume is removed and found again, as if unplugged and plugged in.
- **Machine suspend** first resumes every device selectively suspended and tells any
  device that may signal a remote wakeup for selective suspend's sake not to, since
  the halted controller would turn that into a wake of the machine;
  it then tells [the ones that should](#waking-the-machine).

SuperSpeed links are not suspended: they signal a function wake differently. A
resume costs at least 50 ms before the device's first transfer, somewhat more behind
a hub that suspended too, and up to the hub's interval more behind one that is awake,
as one is for two seconds after it woke with devices behind it still suspended.
The Bluetooth driver's USB transport allows suspend while its controller has no
connection ([bluetooth.md](bluetooth.md#power)), and UsbVideo and UsbAudio while their device is
not streaming. QEMU's xHCI and hub carry suspend, resume and remote wakeup,
and on 2026-11-18, with UsbHid changed for the run to allow suspend, QEMU 11.1
showed:

- On aarch64's hardware set with its tablet moved behind a `usb-hub`, the keyboard,
  the tablet and then the hub suspending once idle, each device suspending before
  its driver bound and resuming in 53 to 64 ms for the driver's first request, a key
  press waking the keyboard's root port in 51 ms, and moving the tablet waking the
  hub, which ran again after 58 ms, and the tablet behind it, read at once and
  running 15 ms after that, the key and the motion arriving. Withdrawing the
  permission 8 s after giving it resumed the four suspended devices, the hub before
  the tablet, each in 56 to 62 ms.
- On x86-64's `useSuspend`, with the same devices added, the keyboard and tablet
  resumed before the machine suspended, the keyboard armed to wake it, all four
  devices restored after waking, and suspended again once idle.

## When a driver ends

A driver is a service the Device Manager opens, so when its program ends the Loader
treats that as it does any service's end
([When a service ends](../library/loader.md#when-a-service-ends)). The Device Manager
notices the connection it opened to the driver close (`watchDriver` in
[devicemanager.cpp](../services/devicemanager/devicemanager.cpp)) and, for each device
the driver took:

- withdraws it, as a removed device is withdrawn, so callers' connections to it have
  already closed with the driver, and watchers see it go;
- removes what it published, if the driver was a bus, asking each child's driver to
  detach, and so on down;
- asks its bus to power it down, which PciBus does only for peripherals with power
  management (see `PciBus::idle` in [pcibus.cpp](pcibus/pcibus.cpp));
- keeps the duplicate of the device handle the driver was given, so the memory
  allocated for the device stays in place however the driver left the device;
- offers it again in a binding pass, which opens the driver's name and so starts it
  again, unless the Loader has given up on it.

The device comes back under a new name, since class names are not reused, and watchers
see that as one device leaving and another arriving.

A binding pass waiting for a bus to say it has published everything stops waiting when
the bus's driver ends, and the ended driver's devices are withdrawn once the pass is
done. The suite's `endEnumeratingBus` ends the [test bus](testbus/testbus.cpp)'s driver
while a pass waits for it, and as it answers a bind.

The kept handles go once the device is known to have been reset, which stops whatever
the ended drivers left it doing:

- **The next driver says so.** `DriverProvider.bind` replies `reset: true` when bind
  reset the device before using it, as the virtio drivers, NVMe, Xhci, AHCI, HDA,
  RTL8168 and iwm do, and the simulated radio, which has nothing to reset.
- **Its bus says so.** A device its bus powered down is woken before it is offered
  again, and `wakeChild` replies `reset: true` when waking reset it, as PciBus's does
  for a function leaving D3hot without No_Soft_Reset.

Until then the ended drivers' memory stays with the device beside the next driver's. A
driver that takes its device as it finds it, as AmdGpu and AmdMp2 do, leaves `reset`
false, so that memory, like that of a device no driver takes again, is kept until the
machine restarts. The drivers whose devices do no DMA of their own leave it false too,
and their kept handles hold no memory. A device its bus withdraws, or whose bus's
driver ends, lets go of what was kept for it at once.

For a device an IOMMU translates, the kept memory stays in the device's translation at
addresses the next driver is never given, so a device still working through what an
ended driver gave it writes where it did before, and nowhere the next driver uses.
Elsewhere the pages are only kept from being reused. Message interrupts are not kept:
the ended driver's go with its handles, and where they were remapped, a device still
raising one faults. The suite's `IOMMU held memory`, run with `--iommu`, ends the
[test device](iommutest/iommutest.cpp)'s driver twice and checks the device can still
write the ended driver's memory after a bind that did not reset it, and cannot after
one that did.

Some devices cannot go away without the machine going too:

- **The system volume's disk.** Volumes withdraws the volumes on a disk that leaves,
  and the namespace ends when the system volume is among them, which restarts the
  machine because Vfs is essential. The same happens when the disk is unplugged.
- **The display.** The Compositor ends when its display's driver does, since the
  device bound again is one it does not have, and the Compositor is essential.
- **The firmware device.** The Acpi service is essential: Power, the Compositor,
  Wireless and the Device Manager open `firmware/0` by name and would not find it again.

Other services find a rebound device as they find a hot-plugged one: the Compositor's
input and Network by watching their classes, Audio by listing outputs when it next
starts playing. The suite's `rebindFailedDriver` ends the simulated radio's driver and
checks its device is bound again by a new process.

## PS/2

The 8042 is the PC's other input path, available before any bus is enumerated;
laptop keyboards and touchpads are usually behind one. It uses three programs, split
as AHCI's two are. `I8042` owns the registers, both interrupt lines and command
sequencing, and publishes one child per port that passed its interface test, as
`ps2:port1` and `ps2:port2` with a shared `ps2:port`, or with
[multiplexing](#multiplexing) the keyboard's port and four auxiliary ports,
`ps2:aux0` to `ps2:aux3`. `Ps2Keyboard` and `Ps2Mouse`
both claim `ps2:port`, send Identify, and decline the other's devices: a keyboard
replies 0xab and a pointer 0x00, 0x03 or 0x04. Ports are untyped, so the device's
reply, not the port number, decides.

Two devices are bound, since firmware describes the controller and its second port
separately: `acpi:PNP0303` carries the I/O ranges and the first port's interrupt,
and the pointer device only the second port's, by `PNP0F13` or another of the
identifiers Linux's i8042 binds for one (in [i8042.json](i8042/i8042.json)). Either
may be offered first, so neither bind declines for lack of the other. The second
port is tested, enabled and published only once its device has been bound, as Linux
leaves the port alone when the namespace has no pointer: arriving first, the device
makes the port part of the controller's start; arriving after, it has the controller
initialized again with the port. The Dell XPS 13 DX13260's pointer device reports
itself absent, so its second port is never touched.

[Ps2Port](ps2.capnp) is the transport: send one byte and receive the reply, plus a
stream of unprompted bytes. A command waits up to a second, or as long as it asks,
up to five; a reset asks for four, as Linux's libps2 gives one, since the device runs
its self test before replying. A command waits out its whole time when fewer bytes
arrive than it asked for, so drivers request exactly the number their command
returns. Bytes are routed to a port by the status register's auxiliary bit, and its
source bits while multiplexing, rather than by which interrupt fired, so one drain
serves both lines and a command can distinguish its reply from another device's
reports. A reply starts with an acknowledgement, a refusal or an error, all from 0xfa
up, so a byte below that which arrives before any of them was sent before the device
read the command, such as a key from a keyboard sent Set LEDs while it reports, and goes
to the port's stream, as Linux's libps2 passes it on; once a reply has started, every
byte is the reply's.

Translation stays enabled: the keyboard is set to scan code set 2 and the
controller translates it to set 1, which `Ps2Keyboard` decodes. A make code for a
key already down is reported as a repeat, since PS/2 keyboards generate their own
typematic repeat, distinguishable from a new press only by the absence of an
intervening break. `Ps2Mouse` enables the wheel with the sample-rate sequence, then
the side buttons with the five-button one, reports relative motion, and
resynchronizes on the always-set bit of a packet's first byte. A setup step that
fails starts the setup again from the reset after 0.5 and then 1 s, and each failure
is logged with the command and what answered it. A device that announces a reset of
its own (0xaa then 0x00 where a packet would start) is set up again, as Linux's
psmouse does, unless the announcement came within 250 ms of a setup, whose own reset
it may echo.

### Multiplexing

A controller that offers active PS/2 multiplexing has four auxiliary ports in place
of one, and `I8042` puts it in that mode, as Linux does, after the controller's self
test: it loops 0xf0, 0x56 and 0xa4 through the auxiliary port (command 0xd3), and a
multiplexer echoes the first two and answers the third with its version. A command
to auxiliary port n is prefixed with 0x90 + n, each port is enabled the same way,
and a byte from one carries the port's number in status bits 6 and 7 and an error
in bit 2. The specification has a port with no device answer a command with an
error at once, so its command fails without waiting. All four are published. Before a suspend and when the
machine stops, the controller is put back in the merged mode with the matching
handshake (0xf0, 0xf6, 0xa5, whose last answer is not checked, as Linux does not
check it), as Linux leaves it for firmware; resuming detects
multiplexing again, and a command after a stop that did not happen turns it back on.
`i8042mux=0` on the boot command line keeps the merged mode. QEMU's 8042 does not
multiplex, so the suite runs only the merged mode.

Without it, the controller merges every device on its auxiliary port into one. On
the HP EliteBook 745 G6, whose controller multiplexes (version 1.1 under Linux),
those are the pointing stick and the touchpad's PS/2 side
([The AMD MP2](i2c.md#the-amd-mp2)), and a command reached both: merged, the stick
never answered Set Defaults, and a reset sent while the touchpad's HID-over-I2C side
was being reset was acknowledged and then nothing came back for three seconds
(2026-11-18). Multiplexed, the touchpad's PS/2 side is a port of its own. On a
multiplexed port, `Ps2Mouse` sends a pointer Synaptics' Identify query, as Linux
does every pointer, and declines a Synaptics touchpad whose extended capabilities
(query 0x0c) say it is also reached over another bus, SMBus or HID over I2C: its
driver there drives it as a touchpad. Bound as a mouse, the laptop's stopped
answering its reset after a resume. On a merged port it is driven, since the stick
may be there too.

A pointer on a multiplexed port that does not answer Identify as a Synaptics touchpad is taken for
the laptop's pointing stick, and `Pointer.describe` says so (`pointingStick`, identity
`ps2:pointingStick`), so the compositor gives it its own curve and settings
([windows.md](../services/windows.md#mouse-and-touchpad-settings)). Nothing the stick answers need
say what it is: Linux, which tries TrackPoint's queries as well, calls the laptop's a generic mouse.
A mouse in a dock's PS/2 port would be taken for a stick too. Any other PS/2 pointer is a mouse
(`ps2:mouse`), which counts eight times a millimeter, the resolution the driver sets.

The keyboard reports the keys [keyboard.capnp](keyboard.capnp) names: editing keys,
modifiers including Windows/Super and Menu, F1 to F24, the keypad, Print Screen (and
SysRq), Scroll Lock, Pause (and Break), laptop
[brightness keys](../services/windows.md#brightness), and standard
[volume and mute keys](../services/windows.md#volume-keys) and
[media keys](../services/windows.md#media-keys), and HP's
[microphone mute key](../services/windows.md#the-microphone-mute-key). Pause sends no break code, so its
press is reported with a release at once. Of the lights, only Caps Lock's is lit
([Keyboard lights](#keyboard-lights)). The first press of each code with no key is logged
at info, so a laptop's own keys can be identified from a log. Keyboard hot plug,
`Resend` and horizontal scrolling are unsupported.
The virt board has no 8042 and no I/O space.

## AHCI and SATA

Ahci handles `pci-class:01:06:01` and is a bus rather than a block driver: a
controller has up to 32 ports, each of which may hold a disk. For every controller
it is offered it owns the register window, a DMA pool, the single message interrupt
and each port's command list, received-frame area and command table, and publishes
one child per port with an active link, as `ata:disk` or `ata:packet` according to
the port's signature. AtaDisk takes `ata:disk` and publishes Block; nothing takes
`ata:packet`, so optical drives are enumerated but left unbound.

The split follows what each part can know. The controller knows a port has a device
and its link speed; what makes the device a disk is the ATA command set, which
belongs to the disk driver. So [AtaPort](ata.capnp) carries commands rather than
reads: the fields of a host-to-device register frame, which the controller
assembles, pointing its engine at its own DMA memory and returning the task file
registers. The command is structured rather than raw frame bytes, so a driver cannot
set the frame type, port multiplier port or C bit, none of which are its to choose.

AtaDisk does not copy: the buffers its callers transfer through are Ahci's, lent on
(see [Block buffers](#block-buffers)), and a command names one. Ahci copies between
it and the port's DMA buffer under the port's lock, which is why the memory must be
the controller's own. It uses 48-bit commands where
the device has them enabled and 28-bit ones otherwise, reads capacity and logical
sector size from IDENTIFY, and flushes with FLUSH CACHE EXT or FLUSH CACHE. A device
with a write cache but neither command is the one case where `Block.flush` returns
`kNoCall`; a device with no write cache is treated as flushed, since nothing volatile
can be lost.

One command is outstanding per port. A non-queued command owns the task file
registers until the device releases them, so more would require native command
queuing, which is not implemented; each port's `AsyncMutex` admits one at a time. A
command has five seconds unless its caller allows up to thirty; one that fails or is
abandoned leaves the engine holding a slot the driver no longer waits on, so the
port is stopped, its errors cleared and its engines restarted before the next
command.

When the [Power service](../services/power.md) prepares devices for the machine
stopping, AtaDisk flushes the disk's cache and sends STANDBY IMMEDIATE, where the
disk has the power management feature set. A hard disk parks its heads rather than
counting the power going as an emergency retract. A disk in standby wakes by itself
on the next command that touches the medium, so nothing needs resetting. That
command, and the standby, are allowed thirty seconds for a hard disk to spin up.
For 30 s after being prepared, a disk woken this way is put back in standby once
idle for 50 ms, as the NVMe driver does.

Port multipliers, enclosure services, hot plug, staggered spin-up beyond setting the
bit, native command queuing, power management beyond that standby and the packet
command set are unsupported.

## The hardware device set

Both QEMU machines have a second device set, which replaces virtio devices with
emulations of real hardware so the drivers real machines need can be tested.
`tools/run.py <mode> <arch> --hardware` boots it from the same media. Storage uses real controllers instead of virtio-blk: the boot and data
disks on SATA behind an ICH9 AHCI controller, and the system volume on an NVMe
controller, where a laptop keeps it. On the PC, input uses the PS/2 keyboard and mouse
on the machine's own 8042; the virtio set builds the machine with `i8042=off`, since the
controller is built into a PC and disabling it is the only way to exclude it. This
set also covers a relative pointer: the PS/2 mouse reports movement, while the
tablets in the other sets report position. The virt board has no 8042 and uses a USB
keyboard, tablet and mouse on xHCI instead, exercising `drivers/usbhid`. q35 includes an
AHCI controller, so on the PC the drives attach to it and the firmware boots the
first through its own AHCI driver; the virt board has no storage controller, so one
is added. On x86, hardware mode also replaces virtio-gpu with an OVMF-initialized
standard VGA adapter, driven through the
[firmware framebuffer](firmwarefb/README.md), which tests the UEFI display handoff
without relying on a QEMU-specific display driver. The virt board keeps virtio-gpu. The
[Mac model](../tools/macmodel/README.md) has its built-in display with the coprocessor that runs it, a
MacBook's own keyboard and touchpad in place of the USB keyboard, its SSD in place of the
NVMe disk, and its headphone jack and microphones.

## NVMe

[Nvme](nvme/nvme.cpp) handles `pci-class:01:08:02` and publishes Block directly: a
controller's namespaces are not separate devices on a bus the way AHCI ports are.
What follows is in [controller.cpp](nvme/controller.cpp), which `Nvme` shares with the driver
of [an Apple processor's SSD](#an-apple-processors-ssd). How a controller's registers and interrupts
are reached is an `Attachment` ([controller.h](nvme/controller.h)), which also says where the
controller departs from the specification (`Traits`). `Nvme`'s is for PCI Express.
One process drives every controller it is bound to. For each it resets the
controller, identifies it, and takes the first active namespace, or namespace 1 on
a controller older than 1.1. A namespace formatted with metadata, or with blocks
outside 512 bytes to 4 KB, is declined.

Beside the admin queue it creates I/O queue pairs: one per processor, up to four,
as many as the controller grants and as the function has MSI-X vectors for beyond
the admin queue's. The admin queue and each I/O queue signal a message interrupt of
their own, delivered for I/O queue *n* to processor *n* − 1, and for the admin
queue to the processor bind ran on. A function with only MSI, or one whose further
message interrupts cannot be allocated, gets one I/O queue signalling the admin
queue's interrupt.

Each I/O queue with an interrupt of its own runs on a thread of its own, with its
own executor: its callers' requests, its commands, its completions and its watchdog
are all handled there, so the queues proceed in parallel. The process's first
thread keeps the admin queue, a single I/O queue sharing its interrupt, and what
concerns the whole controller: the shutdown, the stopping window, suspend and
resume. While the controller is running, a queue's command goes straight through;
otherwise the queue asks the first thread, which waits out a suspension or brings
the controller back, and the queue waits for its answer. That thread changes a
queue's state only by posting the change to the queue's thread and waiting for it.
QEMU's controller works through every queue in one loop of its own, so the tests
show the queues working side by side but not any gain in throughput, and none has
been measured on hardware.

Each caller that opens the disk is given the I/O queue with the fewest callers, and
all its commands go through that queue. The Volumes service opens a connection per
volume, so separate volumes can use separate queues. A file system's background
connection, a window within its volume's, is a caller of its own, so on a controller
with several queues a volume's prefetch and discards usually run on another queue and
thread than the reads its faults wait for. That keeps them from waiting behind those
reads, but not a discard from holding them up: the laptop's SSD answered no read on
any queue while a discard was in the device, so desktopfs sends discards only while
its volume is quiet ([storage.md](../services/storage.md#discarding-free-blocks)).

The Device Manager's 4 MB pool holds the admin queue and its one-page buffer, then
an equal region per I/O queue: its submission and completion queues and seven
128 KB transfer slots, each with its own PRP list. A command copies between a slot
and the caller's lent buffer as VirtioBlock's does, limited to the slot and to the
controller's MDTS. One read or write is sent as up to eight such commands at once, as much
as the largest buffer a caller borrows (1 MB with 128 KB slots), which `Block.info`
reports as its `maximumTransfer`; a read's segments, each split the same way, all go at
once too. The call answers how far through them it got before the first that failed. Up to seven commands are outstanding on each queue, and one
arriving when all of its queue's slots are busy waits for one, even if another queue has
some free. `Block.flush` sends Flush, on the caller's queue, when the controller
reports a volatile write cache, and succeeds at once when it has none. Flush covers
every write the controller completed before it was submitted, through any queue.

A controller that supports Autonomous Power State Transitions is given a table
for them after its queues exist, so an idle drive drops to its non-operational
power states without the driver asking. The choice follows Linux's defaults:
the deepest non-operational state whose entry and exit latencies total at most
15 ms is entered after 100 ms idle, and the deepest totalling at most 100 ms
after a further 2 s. A state whose exit alone takes longer than 100 ms is never
used. The driver reads the feature back, and the "Took" log line names the
states in use. A controller that refuses keeps running in its operational state.
QEMU's controller does not support the feature, so only hardware exercises it; the
HP laptop's Toshiba XG6 takes the table.
The shutdown described below resets the controller, and the table is not given
again to one brought back during the stopping window.

A watchdog for each queue gives up on a command after five seconds. It runs only
while the queue has a command outstanding, so an idle drive does not wake the
driver. A slot whose command timed out stays reserved until the controller
completes it, since the controller may still be writing to its buffer. Nothing aborts or resets a controller that
stops answering.

A drive presents the [`sensors` class](sensors.md) beside Block. Its readings come from
the SMART / Health Information log page: the drive's temperature, with the temperatures
Identify Controller says it warns and may fail at, each further sensor it has, how long
it has been above those temperatures or slowed itself against heat when that is not zero,
and its hours powered on, power cycles and unsafe shutdowns. The page is read on the
first thread when a caller asks, at most every ten seconds, so watching it leaves the
drive time in its deeper power state. A drive that fails the command is not asked again,
and one suspended or shut down reports nothing rather than being brought back.

When the [Power service](../services/power.md) prepares devices for the machine
stopping, the driver waits for outstanding commands and sends the normal shutdown
notification (`CC.SHN`). It waits for `CSTS.SHST` for the controller's declared
entry latency, at least 5 s and at most 60 s. A controller that has shut down
runs nothing until it is reset, but services still page code in from its volumes
until the power goes, and the stop may fail. So the next command resets and
re-enables the controller. For 30 s after being prepared, a controller brought
back this way is shut down again once idle for 50 ms, and at once if the Power
service asks again, which it does before each power action.

Further namespaces, spreading one caller's commands across queues, interrupt
coalescing and host-selected power states are unsupported.

### An Apple processor's SSD

[AppleNvme](applenvme/applenvme.cpp) handles `dt:apple,nvme-ans2`, the SSD inside an M1 Pro. Its
controller is NVMe's as far as the registers, the commands and the completions go, and a
[coprocessor](rtkit/README.md) carries them out. The driver is NVMe's with these differences:

- **Only DesktopOS's partitions are written.** Before anyone can open the disk, the driver reads its
  primary partition table, and takes what may be written from that: the partitions with DesktopOS's
  [own types](../services/storage.md#partition-types), and the EFI system partition once there is a
  system slot beside it. A disk with none of ours, whose table does not check, or on which any two
  partitions overlap, is read only to every caller. A write has to be within one of those partitions
  ([guard.cpp](applenvme/guard.cpp)), and the driver looks just before the controller would see it,
  whoever asks. It sends nothing else that changes the disk: no discard, and no format, erase or
  firmware command.
- **The coprocessor starts first**, and has to be put to sleep and stopped after the controller is
  shut down. A stopped one starts from a reset. So a disk asked for more after its shutdown takes the
  coprocessor through all of that.
- **One I/O queue**, of 16 commands at once, on the driver's first thread. It and the admin queue
  share one interrupt, a line that stays raised while a completion is unread, and one set of command
  identifiers.
- **Each command goes to the entry of its identifier**, not to the queue's tail, and the doorbell is
  given the identifier.
- **A filter says what memory each command may reach.** Every command has an entry in it, which
  repeats the command's addresses and length and the direction. The driver has the entry forgotten
  before the memory is used again. The memory the coprocessor's logs go to is allowed by another
  filter (`apple,sart`), which is given that one range.
- **It is not asked** to list its namespaces, for a number of queues, or to save power by itself.

Nothing translates the addresses this SSD uses, so those two filters are what confines it.

## A Mac's PCIe host

PciBus handles `dt:apple,pcie`, the host of an Apple silicon Mac, as it does any other once it is on.
Firmware leaves it off, so PciBus first does what the machine's own firmware does on a PC
([appleports.cpp](pcibus/appleports.cpp)):

- It tells the Device Manager that it has published everything (`DeviceManager.enumerated`) before it
  starts. The system volume is mounted once every bus has said so, and the drivers of the pins the ports
  need are on it. Nothing behind a Mac's ports is needed before then.
- It has the Devicetree service turn on the host's power, and connects its pins. Nothing of the host may
  be read before, its configuration space included.
- It brings up each port the devicetree has a device behind: the device held in reset while it gets power
  and a clock, then the link. A port whose device's power comes from a pin no driver will turn on is left
  off, as the SD card reader's is. Only the devices behind ports with a link are looked for.
- It numbers the buses behind the ports as the devicetree does, since `iommu-map` names devices that way,
  and tells each port which stream of its [IOMMU](../kernel/iommu.md) each function is.
- It gives each port the address of message interrupts, `kPortMessageAddress`
  ([interrupt_lines.h](../common-include/desktop/interrupt_lines.h)). The kernel gives out the interrupts
  behind it as it does on other machines.

A function's driver asks PciBus for its node in the devicetree (`PciFunction.node`), which has what the
card cannot say itself, such as its network address.

## A Mac's USB-C ports

Each port has a chip that runs it, a USB controller and a PHY between the controller and the plug, and
four drivers share the work:

```text
AppleI2c ──I2cDevice──> AppleTypeC ──UsbcPort──> AppleUsb ──UsbHostSwitch──> Xhci
(the chips' bus)        (the chips)              (PHY and controller)        (the controller, as a host)
```

- **[AppleTypeC](appletypec/appletypec.cpp)** handles `dt:apple,cd321x`, the chip of each port and of
  the MagSafe connector. The chip settles by itself what the port is used for, and which end gives power
  to the other. The driver only reads the outcome, and writes two of its registers, which choose its
  interrupts and clear them ([chip.h](appletypec/chip.h)). It sends the chip no command. It presents the
  class `usbc`, whose `watch` says what is in the port.
- **[AppleUsb](appleusb/appleusb.cpp)** handles `dt:apple,t8103-dwc3`, the controller and its PHY, which
  it finds as the controller's [companion](../services/devicetree/devicetree.md#companions). While a USB
  device is in the port both are on, with the lanes the way up the plug is. They are started from
  nothing for every plug and turned off when it comes out, since a controller left on does not see the
  next device. A port with nothing in it, a charger, or a computer that is itself the host stays off.
- **Xhci** has the controller as `xhci:switched` ([above](#device-removal-and-usb)). AppleUsb turns the
  controller off only once Xhci has said that it no longer uses it.

The PHY's start follows Linux's `atc.c` ([phy.h](applephy/phy.h)), with the calibration of each machine,
which its firmware has and the boot loader puts in the devicetree. The [HDMI port](#a-macs-hdmi-port) has
one too, which AppleDcp uses by the same code. [core.h](appleusb/core.h) is what the controller needs to be
a host. They are tested on the build machine (`meson test "Apple PHY" "Apple USB-C port"`), as is what the
chip says (`meson test "Apple USB-C port chip"`).

An idle controller times its link by a standby clock, whose rate the driver has to give it: with what a
reset leaves there, an empty port looks for a USB 3 device every 1.5 s instead of every 12 to 18 ms, and a
device that tries USB 3 in between gives up. The devicetree does not say the rate. It is 171 kHz on an
M1 Pro, from the time between the looks at eleven settings of the scale, each 1.1207 ms longer for each
step where the controller counts 192 periods of 16 kHz (2027-01-01, the link state in the controller's
register 0xd050, read every 20 µs on a port with only a USB 2 keyboard in it).

A port carries USB 2 and USB 3. Of a display, USB4 or Thunderbolt in it only the USB 2 beside them works.
The controller is behind [IOMMUs](../kernel/iommu.md) of its own.

## A Mac's built-in display

[AppleDcp](appledcp/appledcp.cpp) handles `dt:apple,t6000-dcp`, the [coprocessor](rtkit/README.md) that
runs the panel of a MacBook Pro with an M1 Pro: its power, its modes, its light and what is on it. The
boot loader leaves it running with the screen lit, and the driver takes it over from there. It
presents the class `display`, whose first output has a backlight and the fastest mode of the panel's own
size, which is 3456×2234 at 120 Hz on the 16-inch model. The second output is the
[HDMI port](#a-macs-hdmi-port).

- **Calls.** The coprocessor and the driver call functions of each other's through a megabyte of memory
  they share ([calls.h](appledcp/calls.h)). Which functions there are and what they take
  ([messages.h](appledcp/messages.h)) belongs to one version of Apple's firmware, macOS 13.5's. The boot
  loader says which version a Mac has, and the driver declines any other. Then, as when the coprocessor
  does not start, [FirmwareFb](firmwarefb/README.md) shows the boot loader's screen.
- **Pictures.** A client draws in a frame of ordinary memory, and the driver keeps two pictures of it that
  take turns on the screen. A flush copies what changed to the one that is not shown, has the coprocessor
  show that from the next vertical update, and is answered once it has. So nothing tears, and a client
  that draws a frame after each answer draws one for each update. On the 16-inch model a copy of the whole
  screen takes about 6.7 ms of the 8.3 there are, and frames that change all of it come at about 80 a
  second (2027-01-01, 120 of them timed in the driver).
- **The camera** takes the middle of the first 64 rows, where the devicetree says that there is one
  (`apple,notch-height`). The driver says where it is in the output (`OutputInfo.camera`), for
  [the bar to be beside it](../services/windows.md#beside-a-camera) and end where it does. A buffer without
  those rows is shown below them, and they are black.
- **Variable refresh** is offered from 120 Hz down to 24. The coprocessor is told the slowest rate before the
  mode is set, and when each picture was made with the picture. It shows a picture from the next 240th of a
  second that is at least two after the one before, so those asked for 11 ms apart are two or three of them
  apart. On the 16-inch model it does so without a slowest rate as well, and takes as much power while nothing
  changes, 8.1 W with the panel's light at 31% (2027-01-02, the SMC's reading over 9 s in each case). What
  turning variable refresh off changes is when the compositor draws.
- **What the GPU drew** is shown where it is, without a copy. The [GPU](applegpu/README.md) is another
  device with another driver, so `Display.accelerator` gives a [`Gpu`](gpu.capnp) of this driver's own
  ([accelerator.h](appledcp/accelerator.h)), which only adopts and presents the other's buffers
  ([GPU devices](gpu.md#gpu-devices)). Each display that shows one has it entered in its own IOMMU then, and
  lets it go once the buffer is closed and something else is on the screen. It shows 32-bit linear ones of
  the lit mode's size, with eight bits a component or ten, in rows a multiple of 64 bytes apart.
- **Color.** The panel is a Display P3 one and has no EDID, so the driver writes one that says so
  ([panel.h](appledcp/panel.h)), with the size the devicetree gives. Without a size there it gives none, and
  the panel is taken as sRGB. A picture is in the panel's own colors, to which the compositor
  [converts](../services/color.md#composition): `setColor` answers `kNoCall`, and so do `setCursor` and
  `moveCursor`, since there is no cursor plane.
- **Light.** The panel is lit from 2 to 500 cd/m², rising evenly with the level ([light.h](appledcp/light.h)).
  A change goes with the next picture, or alone if there is none.
- **Blanking** turns the panel off, which takes about 0.1 s, and lighting it again about 0.2 s.
- **Memory.** The coprocessor, its DMA and the display are behind [IOMMUs](../kernel/iommu.md) that are
  locked and translate already when the kernel starts.

A coprocessor that crashes or does not answer within 2 s is lost until the machine restarts. The driver
then ends, [which restarts it](#when-a-driver-ends).

What does not need the coprocessor is tested on the build machine (`meson test "Apple display
coprocessor"`), and the rest on [the Mac model](../tools/macmodel/README.md) with `--hardware`.

## A Mac's HDMI port

Another coprocessor of the same kind runs the HDMI port of a MacBook Pro with an M1 Pro
(`dt:apple,t6000-dcpext`), and [AppleDcp](appledcp/appledcp.cpp) drives it too, as output 1 of the same
display. The Device Manager binds both devices to the one driver, which says that the second is a *part*
of the first (`DriverProvider.bind`'s `part`), so that the class has one device:

```text
frame ─> coprocessor ─> crossbar ─> PHY ─DisplayPort─> converter ─HDMI─> monitor
         (hdmi.cpp)     (port.cpp)  (applephy)         (a chip on the board)
```

- **Power.** The port and the converter have switches the [SMC](#a-macs-smc) turns on. They, the
  coprocessor and the PHY are on for as long as the driver runs, whether or not anything is plugged in.
- **Plugging in.** The converter raises a pin once something is connected. The driver then connects the
  coprocessor to the PHY and asks it for a display. The coprocessor settles the lanes and their rate with
  the converter by itself, and has the driver set the PHY to them ([port.h](appledcp/port.h)). Then it
  says what modes there are, and gives the EDID. That a display is gone also comes from the coprocessor.
- **Services.** Those requests do not go through the calls the picture does, but through services that the
  coprocessor announces by name on other endpoints, each with two rings in memory it shares with the
  driver ([services.h](appledcp/services.h)).
- **Modes** are those the coprocessor says the display and the link can do, up to 5120×2160, with the one
  the display prefers first. There is no variable refresh, no HDR and no sound.
- **Pictures, color, memory and blanking** are as the [built-in display's](#a-macs-built-in-display), which
  [screen.h](appledcp/screen.h) has for both.

If this coprocessor cannot be started, crashes or does not answer, its output is not there or has nothing
connected until the machine restarts. The built-in display goes on.

What does not need the hardware is tested on the build machine (`meson test "Apple HDMI port"`), and the
rest on [the Mac model](../tools/macmodel/README.md) with `--hardware --outputs 2`.

## A Mac's SMC

[AppleSmc](applesmc/applesmc.cpp) handles `dt:apple,smc`, the system management controller of an Apple
silicon Mac: a [coprocessor](rtkit/README.md) that runs its power, battery and fans, whose values are
*keys* of four letters. It presents the `firmware` class, as the [ACPI service](../services/acpi/acpi.md)
does on a PC, with the battery, the charger, the lid, the power button and turning the machine off. It
answers that there is no sleep.

It writes few keys: `MBSE`, which says what the machine is about to do; once as it starts `NTAP`,
which has the SMC send a notice when something happens; and the power switches of the Wi-Fi and
Bluetooth card (`gP0d`), the HDMI port (`gP17`) and the chip that makes HDMI of what a display sends
(`gP06`). A notice says what it is about, and the driver passes it on as an event; callers then
read what they want to know. Charging and the fans are left to the SMC.

- **The power switches** are pins of a GPIO controller, as the devicetree describes them, so the driver
  presents the `gpio` class. It turns one on when [PciBus](#a-macs-pcie-host) brings up the card's port,
  and the other two when [AppleDcp](#a-macs-hdmi-port) starts the HDMI port. It refuses every other pin
  and turning one off.
- **The battery** is read on each call ([keys.cpp](applesmc/keys.cpp)), in mAh. Its remaining charge
  comes with its two bytes in either order, by the version of the SMC's firmware, and the order that
  agrees with the percentage is taken.
- **The sensors** are those the devicetree names under `apple,smc-hwmon`, of its temperatures, fans and
  power, without the ones the SMC does not have. They make the `sensors` class
  ([sensors.md](sensors.md)).
- **The time** is the SMC's clock and an offset the power chip keeps. The kernel has no clock to read on
  a Mac, so the driver sets the system's when it starts, unless something has by then. The offset is
  never written, so a time set here does not outlast the machine being turned off.

A Mac also keeps a few values about starts and stops in its power chip, which outlast both. No driver
can reach that chip, so AppleSmc asks the Devicetree service to read and set them
([the power chip](../services/devicetree/devicetree.md#the-power-chip)):

- When it starts, it logs and clears the starts the firmware counted as failed or panicked. Enough of
  them have the firmware start its recovery system instead.
- To turn the machine off, it has the chip note that the machine stops in order and is to stay off,
  between telling the SMC that it will turn off and to do so. Without the second note the Mac
  restarts.
- For a restart it has the chip note that the machine stops in order and is not to stay off, and
  answers that it does not restart the machine, which leaves that to the kernel and its watchdog.


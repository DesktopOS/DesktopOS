# I2C, SPI, HID and touchpads

Laptop touchpads, touchscreens and some keyboards are HID devices on an I2C bus rather than
on PS/2 or USB. A touchpad reached this way reports each finger, which PS/2's emulated mouse
cannot, and that is what scrolling and other gestures need. The keyboard and touchpad of
Apple's laptops with an M1 are on an SPI bus, and speak a [protocol of
Apple's](#apples-hid-over-spi).

```text
ACPI namespace ─i2cDevices─> AmdMp2 or LpssI2c ─I2cDevice─> I2cHid <─Gpio─ AmdGpio or IntelGpio
                               (I2C bus)                  (HID transport)
PCI 1022:15e6 (MP2 mailbox) ──┘     │                         │ HidDevice
PCI 8086:4d51 (LPSS I2C) ───────────┘                         v
                              HidTouchpad (touch pad) or HidTouchscreen (touch screen)
                                                               │ Touchpad or Touchscreen
                                                               v
                                                          compositor
```

Neither QEMU machine has an I2C bus. The drivers above are x86-64 only, since what is on
their buses is described in the ACPI namespace. Those for [Apple's I2C controllers](#apples-i2c-controllers)
and for SPI are for ARM machines, whose [devicetree](../services/devicetree/devicetree.md)
describes what is on a bus, and the [Mac model](../tools/macmodel/README.md) has the devices. The
HID layer above them is not tied to a bus or an architecture.

## Who publishes an I2C device

An I2C device has no registers, only an address on its controller's bus, so its driver needs
a transport that only the controller's driver can provide. The [ACPI service](../services/acpi/acpi.md)
therefore does not publish a device whose `_CRS` holds an `I2cSerialBus` connection. The
controller's driver asks for them with `Acpi.i2cDevices(controller)`, passing its own device
name, which is the controller's absolute namespace path. Connections are matched by path after
resolving the `ResourceSource` the AML wrote, which is often relative and unpadded
(`\_SB.I2CA` names `\_SB_.I2CA`).

The controller then publishes each device under its ACPI name and identifiers, with an
[`I2cDevice`](i2c.capnp) transport bound to that device's address and the bus's clock. A
class driver cannot address anything else on the bus. The bus runs at the slowest of its
devices' declared maximum speeds.

`I2cDevice.transfer` is a write followed by a read. A controller need not hold the bus
between them: the MP2 sends a stop and starts a second transaction rather than a repeated
start. HID over I2C tolerates this, and Linux runs it the same way on that hardware. An
Intel LPSS controller joins them with a repeated start, as Linux does there.

A device's `GpioInt` connection (its interrupt, as a pin of a GPIO controller) is parsed
and returned by `i2cDevices`. The controller driver passes it on through
`I2cDevice.describe`, since the I2C bus carries no interrupts; see
[GPIO interrupts](#gpio-interrupts). Where a devicetree describes the device, `I2cDevice.node` gives
its driver the node, for its other pins and properties.

## The AMD MP2

On Raven, Renoir and Cezanne processors the I2C buses that firmware gives to touchpads are
behind the Sensor Fusion Hub's MP2, a microcontroller. The host asks it for each transfer
through a mailbox in BAR 2 of PCI function `1022:15e6`. [AmdMp2](amdmp2/amdmp2.cpp) follows
Linux's `i2c-amd-mp2-pci.c` and `i2c-amd-mp2-plat.c`, since AMD has published no
specification. AMD wrote those files and licensed them GPL-2.0 or BSD-3-Clause; the
driver takes the protocol from them, not their code.

Firmware describes the two halves separately, and the one program binds both:

- `pci:1022:15e6`, the mailbox: its registers, a message interrupt and a 4 KB buffer for
  transfers of more than 32 bytes. Shorter transfers travel in the mailbox registers.
- `acpi:AMDI0011`, one per bus. Its `_UID` is the bus number the MP2 knows (0 or 1).

They can arrive in either order. A bus reports `enumerated` as soon as it is bound, without
waiting for the mailbox, which might never arrive. It publishes its devices once it has both
its description and the mailbox, and that publication starts a binding pass of its own.

The data registers are shared by both buses, so one command is outstanding at a time. A
command is answered through a per-bus event register and the function's interrupt. A command
with no answer after 250 ms, Linux's limit, fails with `kTimedOut`. Before it fails, the
event registers are read once more, which also covers a message that never arrived. A bus
whose enable is refused is logged and published anyway, as Linux does.

At startup only the event registers are cleared. Writing a command register sends a command
(zero is a read of nothing from address zero), and its answer arriving later is taken for the
answer to whatever was sent next.

On the HP EliteBook 745 G6, `\_SB_.I2CA` (bus 0) holds the Synaptics touchpad
`\_SB_.I2CA.TPAD` (`SYNA308D`, compatible `PNP0C50`) at address 0x2c and 400 kHz. Its
interrupt is pin 18 of `\_SB_.GPIO` (`AMDI0030`), level-triggered and active low. Its pointing
stick is a separate PS/2 device: Linux finds an active-multiplexing 8042 with the stick on one
auxiliary port and the touchpad's PS/2 interface on another. [I8042](i8042/i8042.cpp) multiplexes
the same way ([Multiplexing](README.md#multiplexing)).

## Intel LPSS

On Intel processors the I2C buses firmware gives to touchpads and touchscreens are the Low
Power Subsystem's: each is a PCI function whose BAR 0 holds a Synopsys DesignWare I2C master in
its first half kilobyte and Intel's private registers (resets, latency tolerance, and what the
function is) at 0x200. [LpssI2c](lpssi2c/lpssi2c.cpp) drives them, following Linux's
`intel-lpss` and `i2c-designware` and OpenBSD's `dwiic(4)` (ISC); the registers are the
DesignWare databook's. Its manifest lists the device IDs whose input clock it knows: Wildcat
Lake's four, which Linux's table runs at 100 MHz. Other processors' controllers take another
clock, so each must be added with its own.

At bind it brings a function firmware left in D3hot to D0, turns memory decoding on, checks the
private capabilities say I2C, resets the function and writes BAR 0's address to the remap
register, as `intel-lpss` does, and checks the controller is a DesignWare master. The bus
timing is computed as Linux computes it, from the clock and Intel's fall and hold times for
these platforms; on the XPS 13 it gives the counts Linux programmed (fast mode 0x4a high and
0x96 low, standard 0x19e and 0x1ea, SDA hold 0x10004). It then finds its own namespace device
with `Acpi.pciFunction`, runs its `_PS0` as Linux does entering D0, and publishes the devices
`i2cDevices` names, at 400 kHz unless a device takes only 100 kHz. Fast mode plus is not set
up.

A transfer disables the controller, sets the target address, enables it, and keeps the
transmit FIFO fed with the bytes to write and then the reads, the first read with a repeated
start and the last command with a stop, never queuing more reads than the receive FIFO holds.
It ends at the stop with every byte read, or at an abort, which the abort source explains (an
address or data byte not acknowledged fails with `kUnexpected`); a second without either fails
with `kTimedOut`. The function has no MSI, so its interrupt is a pin the namespace routes
([Wired lines](README.md#wired-lines)); each interrupt masks the controller's sources before
the line is acknowledged, and the transfer arms them again for what it waits on next. A
controller offered without its line, or whose registers moved for 50 ms without an interrupt, is
polled every 250 µs instead, and the log says which.

On the Dell XPS 13 DX13260 the touchpad is on `\_SB_.PC00.I2C5`, PCI 00:19.1 (`8086:4d51`),
whose INTB the `_PRT` routes to line 21: `\_SB_.PC00.I2C5.TPD0` (`GXTP7863`, compatible
`PNP0C50`), a Goodix pad at 0x2c, 400 kHz, its interrupt pin 18 of `\_SB.GPI1`,
level-triggered and active low. The touchscreen is on `\_SB_.PC00.I2C4`, 00:19.0 (`8086:4d50`):
`\_SB_.PC00.I2C4.TPL1` (`LXT2021`, compatible `PNP0C50`) at 400 kHz, its interrupt pin 44 of the
same controller, `GPP_E_18`, configured as the touchpad's is. Firmware picks TPL1's `_HID` from a
variable (`TLTP`) among `LXT2021`, `LXST2023` and `LXST2024`; I2cHid binds each by `PNP0C50`.
Linux's reads of the pad's descriptor and reports use the repeated start.

## Apple's I2C controllers

[AppleI2c](applei2c/applei2c.cpp) drives the controllers in Apple's processors (`dt:apple,i2c`), whose
registers are those of OpenBSD's `apliic.c` (ISC). It asks its `DevicetreeNode` for the devices on the
bus and publishes each with an `I2cDevice` bound to its address, whether or not there is a driver for
it. A controller gets its power and its pins at the first transfer, so one whose devices nothing uses
is never turned on.

The driver puts a whole transfer in the controller's FIFO, which holds writes and reads of up to 64
bytes, joined by a repeated start. It ends with an interrupt, or as `kTimedOut` after 100 ms, and after
any failure the FIFOs are emptied and the bus is let go.

The devices a driver takes are the chips that run a Mac's [USB-C
ports](README.md#a-macs-usb-c-ports).

## HID over I2C

[I2cHid](i2chid/i2chid.cpp) implements version 1.00 of Microsoft's HID over I2C protocol for
any `acpi:PNP0C50` device published with a transport. It declines one without a transport.
It:

1. Asks the ACPI service for the HID descriptor's register. The register is the answer to
   the device's `_DSM` with UUID `3cdff6f7-4267-4555-ad05-b30a3d8938de`, revision 1,
   function 1, which `Acpi.deviceSpecific` evaluates.
2. Reads the 30-byte HID descriptor, then the report descriptor it names, and parses it.
   The descriptor is the first transfer to the device, so a device still asleep or coming
   back from a reset refuses it: it is read again after 0.5, 10, 100, 500 and 1000 ms
   before the device is given up on, and the log says why the last read failed.
   The report descriptor is logged at debug, so `log=info,I2cHid=debug` records it.
3. Sends SET_POWER (on) and RESET, waits 100 ms, and reads the input register once to take
   the reset's empty report.
4. Publishes the HID device and reads its input register into a queue of 256 reports.

A device asserts its interrupt while a report is waiting (7.4). Where `I2cDevice.describe`
gives the device an interrupt, I2cHid finds the GPIO controller it names among the `gpio`
devices by firmware name, waiting up to five seconds for its driver to bind, and claims the
pin. Opening the controller takes `devices:gpio` in I2cHid's manifest
([declared use](../library/loader.md#declared-use)); without it the Device Manager refuses the
open and the device is polled. Each time the pin fires it reads the input register once and
acknowledges the pin; a device with another report keeps the pin asserted, so it fires again. A
read every second besides catches a report whose interrupt was lost, taking up to 16 reports. A
device read without asking should answer a length of zero, as the EliteBook's touchpad does, but
the XPS 13's answers with its last report again, which delivered would count as input and keep the
screen from going idle; a report such a read finds that is the same bytes as the last one
delivered is dropped, and the first is logged.

Without an interrupt, or without a driver for its controller, input is polled: every 3 ms
while the device has reported in the last half second, and every 20 ms otherwise. The
EliteBook's touchpad sends a frame every 7.1 ms, so a slower active rate would lose frames,
and the idle rate is what the first frame of a touch can wait. A device with nothing pending
answers a read with a length of zero. Which of the two a device uses is logged at info.

GET_REPORT and SET_REPORT for features go through the command and data registers. Transfers
are serialized, since a feature request's write and read must not interleave with a poll's.
The EliteBook's touchpad refuses GET for some features it accepts SET for, Input Mode among
them.

## GPIO interrupts

A GPIO controller's pins carry the interrupts of devices on buses that have none, as I2C
devices' are. Its driver publishes the class `gpio` ([gpio.capnp](gpio.capnp)): a consumer
claims a pin as an interrupt, level-triggered or on an edge and active high or low, and is
given one end of an [event pair](../common-include/base/system/event.h), on which the driver
sets `kGpioFired` ([gpio.h](gpio.h)) each time the pin fires. A pin that fires is held until the
consumer acknowledges it, after servicing its device, as the kernel holds a level-triggered line
until its driver acknowledges. The consumer clears the bit before acknowledging, so a firing
cannot be lost between the two. A claim ends when the consumer's end of the event is closed, so a
driver that is started again can claim its pin. A driver may also `read` a pin's level without claiming it, as the
Intel audio driver reads the XPS 13's speaker ID from two pins firmware describes with a
`GpioIo`; reading changes nothing.

[AmdGpio](amdgpio/amdgpio.cpp) drives the controller in AMD's processors (`acpi:AMDI0030`):
one 32-bit register per pin, and one interrupt line for all of them. The layout and order of
operations follow Linux's `pinctrl-amd.c` (GPL-2.0), the description the driver was written
from; it takes register offsets, bit positions and sequence, not that file's code. When the
line fires, the driver reads the status registers, each bit of which covers four pins. For
each pin pending and delivering, it holds the pin, clears its status by writing it back, and
tells the pin's consumer. It turns off a pin that fires with no consumer, as Linux does, since
a pin firmware left enabled would otherwise interrupt forever. It then signals end of
interrupt to the controller, acknowledges the line, and reads the status again for a pin
that fired meanwhile.

Claiming a pin sets its trigger and polarity and waits for the controller to show the pin's
enable bit, which it hides while a debounce timer runs; Linux waits the same way, without a
bound, where this gives up after 100,000 reads. At startup the driver clears every pin's
wake-from-sleep bits, as Linux does, and leaves the rest as firmware set them. It does not
drive pins as outputs or change their functions; `read` returns a pin register's status bit.

On the HP EliteBook 745 G6 the controller is `\_SB_.GPIO` at 0xfed81500, on interrupt 7,
level-triggered and active low, and the touchpad is its only consumer: pin 18, level-triggered
and active low.

[IntelGpio](intelgpio/intelgpio.cpp) drives the controller in Intel's processors since Meteor
Lake (`_CID INTC105F`), which describes itself with `_DSD` properties rather than a table per
processor, as Linux's `pinctrl-intel-platform.c` reads them; the register layout and order of
operations follow that file and `pinctrl-intel.c` (GPL-2.0), as with AmdGpio. Each community
of pads is an ACPI device with its own registers, so one bind each: its `_DSD` gives the
offsets of the ownership, configuration lock, host ownership, interrupt status and interrupt
enable registers, and its Hierarchical Data Extension names a package per pad group with the
group's name and pad count ([firmware.h](firmware/firmware.h) reads both). The community's
revision register says whether each pad has four configuration registers or two and how
ownership is packed, and its PADBAR register where the pads' configuration starts. Pins are
numbered across the community's groups in order, as `GpioInt` numbers them.

At startup every pin's interrupt is disabled and its status cleared, as Linux does. Claiming a
pin checks the host owns it and that it is not in ACPI mode (whose status never changes), sets
its trigger and polarity unless firmware locked the pad, in which case it checks them, clears
its status and enables it. When the line fires the driver reads the status of each group with a pin
enabled, masked by its enables, and for each pin pending disables it, clears its status and tells
its consumer; acknowledging clears its status and enables it again, so a level still asserted
fires again. Reading a pin, which needs no ownership, returns what its pad drives if its
transmitter is on and otherwise what it receives, as Linux's `intel_gpio_get` does. Only the
driver writes the enables, so it keeps their values rather than reading them. Reads matter here:
the line fires for every touchpad report, and a read of a community's register takes about 5 µs
on the XPS 13, judging by how long the driver ran for each report in a production x86_64 trace
(`sample -c sample,sched,power`, 2026-12-02).
Every community on the XPS 13 raises line 14, so one pump serves them all
([Wired lines](README.md#wired-lines)).

On the XPS 13 the touchpad's pin is `GPP_F_18`, pin 18 of `\_SB.GPI1`: host-owned, its
configuration locked as a level-triggered, inverted input routed to the GPIO interrupt, which is
what I2cHid asks for.

[AppleGpio](applegpio/applegpio.cpp) drives the controllers in Apple's processors
(`dt:apple,pinctrl`), of which an M1 Pro has several, following OpenBSD's `aplpinctrl.c` (ISC). A
pin has one register, which holds its level, its function, its interrupt's trigger and which of
the controller's seven interrupt lines it raises. The driver uses the first line. The devicetree
names a controller by its path, so a consumer opens the one its node refers to by that name. This
driver also has `drive`, which makes a pin an output, and `select`, which connects it to one of the
chip's own functions; the others answer them with `kNotFound`. It changes only the pins it is asked
to, one at a time, and refuses one firmware locked. It takes no interrupt until a pin is claimed,
since a controller may be another processor's to use.

## SPI

An SPI controller's driver publishes each device on its bus with an [`SpiDevice`](spi.capnp)
transport, bound to that device's chip select, clock and delays. `transfer` is a write, a pause and
a read with the device selected throughout.

[AppleSpi](applespi/applespi.cpp) drives the controllers in Apple's processors (`dt:apple,spi`),
following OpenBSD's `aplspi.c` (ISC). It asks its `DevicetreeNode` for the one device on the bus
and leaves alone a controller that has none, or more than one. It then turns on the controller's
power, has AppleGpio connect its pins, and takes over the chip select. The processor moves each byte
through the 16-byte FIFOs, and never sends more than there is room to receive, so nothing is lost if
the driver is held up in the middle. The controller of a Mac's flash chip never reaches this driver
([Enumeration](../services/devicetree/devicetree.md#enumeration)).

## Apple's HID over SPI

[AppleSpiHid](applespihid/applespihid.cpp) drives the keyboard and touchpad of Apple's laptops with
an M1 (`dt:apple,spi-hid-transport`), one device with one interrupt pin and one pin that enables it.
[protocol.h](applespihid/protocol.h) has the layouts, which are those of OpenBSD's `aplhidev.c`
(ISC), and is tested on the build machine (`meson test "Apple HID over SPI"`).

Everything is sent in packets of 256 bytes with a checksum. A message has a type, a device and a
checksum of its own, and takes as many packets as it needs. The device holds its interrupt low while
it has a packet to send, so each firing of the pin is one read. A damaged packet drops the message
it belongs to.

At bind the driver resets the device with its enable pin, asks what it is, reads the keyboard's
report descriptor and the touchpad's size, and has the touchpad report contacts rather than act as a
mouse. The device says at the end of each request whether it took it, and one it refused or did not
answer is sent again, three times in all.

- **The keyboard** has a report descriptor, so it is published as a [HID device](#hid-devices), which
  HidKeyboard binds and programs open.
- **The touchpad's** descriptor is that of a mouse, and does not cover the reports with contacts. The
  driver reads those itself and serves the class `touchpad` for it, with the
  [queue of frames](hid/contactqueue.h) and [service](hid/touchpadservice.h) HidTouchpad uses. A
  report says where contacts are and not which is which, so each is taken for the nearest one of the
  report before, within a sixth of the surface's width.

## HID devices

A HID transport publishes the device it reaches as one [`HidDevice`](hid.capnp) for each of its
functions: its identity and report descriptor, the input reports the function receives with when
each arrived, and get and set feature. I2cHid is the transport for HID over I2C, and
[UsbHid](usbhid/usbhid.cpp) for USB's HID interfaces
([Device removal and USB](README.md#device-removal-and-usb)). `deviceFunctions` in
[report.h](hid/report.h) decides the functions, the same for every transport:

- **Each application collection is a function**, receiving the input reports whose IDs its fields
  use. So a mouse whose extra buttons send keys, as the Logitech M720 does, is bound by the keyboard
  driver and the pointer driver at once, each reading only its own reports. Each function's device
  is named for its collection, under the transport's name for the whole: `<name>/0001:0006` and
  `<name>/0001:0002`, with `.2` after a second collection of the same usage.
- **A device with a digitizer collection is one function**, its digitizer collections first: a
  touchpad's mouse collection is only its compatibility mode, and its Device Configuration
  collection holds the input mode the touchpad driver sets.
- **A device declaring no report IDs is one function**, since its one report serves every
  collection. Consumer control collections come last in it, so a mouse with media buttons is the
  pointer driver's.

A device that is one function keeps the transport's name. Feature reports are not divided: any
function's device reads and writes any of them. A collection no class driver claims, such as a
vendor's, is published and left unbound.

The identifiers are `hid:<vendor>:<product>`, then each of the function's application collections
as `hid-collection:<page>:<usage>`, in four hex digits apiece. Class drivers claim collections, not
transports:

- [HidTouchpad](hidtouchpad/hidtouchpad.cpp), a Windows Precision Touchpad
  (`hid-collection:000d:0005`); see [Touchpads](#touchpads).
- [HidTouchscreen](hidtouchscreen/hidtouchscreen.cpp), a touchscreen
  (`hid-collection:000d:0004`); see [Touchscreens](#touchscreens).
- [HidPointer](hidpointer/hidpointer.cpp), a mouse or other pointer (`0001:0002` and
  `0001:0001`). It reads the report carrying X and Y in that collection, with its buttons, wheel
  and horizontal wheel (AC Pan), and is absolute when its X field is, answering `Pointer.describe`
  with that field's logical range, and with the transport's name for the device, or its vendor
  and product where the transport gives none. Its identity is `hid:<vendor>:<product>`, then `/`
  and that name where there is one, since QEMU's USB tablet and mouse share a vendor and product. The fourth and fifth buttons are a mouse's side buttons,
  `back` and `forward`; buttons past the fifth are dropped, since `Pointer` names five.
- [HidKeyboard](hidkeyboard/hidkeyboard.cpp), a keyboard (`0001:0006`) or consumer controls
  (`000c:0001`), the collection most keyboards send their volume, mute, brightness and media keys
  and volume knob through. Where the two have report IDs they are two functions, so two instances of
  the driver and two keyboards to the compositor. It derives presses and releases from the
  difference between successive reports, each report saying only which of its own keys are down, and
  generates repeats itself after 500 ms at 30 per second, since HID has no repeat. Of the consumer
  page it maps volume and brightness up and down, which repeat, and mute, play/pause, next and
  previous track, stop, and the [launcher key](../services/windows.md#panel-events), which do not,
  and drops the rest. An Apple keyboard reports its fn key and leaves what that changes to the
  computer, so for one the driver decides it (`appleKey` in [keyboard.h](hid/keyboard.h)): the top
  row does what is printed on it unless fn is held, and with fn the arrows are Home, End, Page Up and
  Page Down, Backspace is Delete and Enter is Insert. It lights Caps Lock through an output report ([Keyboard
  lights](README.md#keyboard-lights)).

`describe` gives the whole descriptor and which of its collections the function holds. HidKeyboard
reads only those. The others read the first collection of their kind in the descriptor, so both
pointer drivers of a device with two mouse collections would read the first.

The transports and class drivers share [report.cpp](hid/report.cpp), which parses input, output
and feature fields, every collection with its parent, and each field's collection, physical extent
and unit, and the decoders beside it for touchpads and touchscreens, pointers and keyboards. They
are tested on the build machine (`meson test "HID reports"`) against the EliteBook's and the XPS
13's touchpads' descriptors and reports, the XPS 13's touchscreen's descriptor, a Logitech MX
Master 3S's, that of the interface QMK's keyboard firmware puts its media keys on, and descriptors
written out by hand.

A variable item whose report count runs past its usages repeats the last usage, as the
specification says, and those slots become one field holding that many values rather than a
field each: the XPS 13's touchpad declares vendor feature reports of 256 and 736 bytes under one
usage apiece, which as single-value fields would pass the parser's bound of 512 fields and fail
the whole descriptor. The transports also share
[functions.cpp](hid/functions.cpp), which serves each function to its class driver and to programs.

## Programs

A program reaches a HID device as WebHID and the Gamepad API in Chromium, tools for security keys
and keyboards' own settings, and [game controllers in Linux](../services/vms.md#game-controllers)
need: each function a transport publishes also has a name in the class `hid` ("hid/0"), whatever
class driver is bound to it, or with none, as a game controller has. The transport serves that name
itself ([bus-presented classes](README.md#authority-and-binding)), so opening it needs the scope
`devices:hid`, which an installed application has only once a person approves it on its review
sheet ([what a bundle may use](../library/loader.md#what-a-bundle-may-use)) and a full-access
program has. Programs and class drivers speak the same [HidDevice](hid.capnp), with these
differences for a program:

- **Its own FIFO.** Each connection queues the function's input reports for itself, up to 256,
  dropping the oldest, so a program reading takes nothing from the class driver or from other
  programs.
- **Only the function's own reports.** A program reaches the input reports of the function's
  collections and the output and feature reports whose fields are in them, and is refused any
  other report ID with kAccessDenied. A class driver reaches every feature report of the device,
  since a feature in one collection can govern another's input.
- **Withheld input and output.** A function with a keyboard, keypad, pointer, mouse, digitizer
  or system control collection (`withheld` in [report.h](hid/report.h)) gives a program none of
  its input reports and takes none of its output reports: `read` and `setOutput` fail with
  kAccessDenied, and `describe` says so. Its feature reports are not withheld. Chromium protects
  the same collections, but digitizers, from web pages. Since a device that declares no report IDs
  is one function, a keyboard with a vendor collection and no IDs is withheld whole.
- **Requests of the moment.** A program's output report to a Bluetooth peer that is disconnected
  fails, where a class driver's is kept for the next connection.
- **The connection ends with the device.** So a program learns that a device is gone whether or not
  it is reading it. A Bluetooth peer is gone once it is forgotten, not while it is disconnected.

`describe` adds the facts a program groups and remembers a device by: the bus, the transport's
name for the whole device, the same for each of its functions, a USB device's serial number string,
and which of the descriptor's application collections the function holds. The suite's
`useHidDevices` opens every function as a program and checks what is withheld (the USB keyboard,
tablet and mouse in the aarch64 hardware set), and `useBluetooth` sends the simulated MX Master 3S
a HID++ request through its vendor collection and reads the answer, which its class driver never
sees.

## Touchpads

[HidTouchpad](hidtouchpad/hidtouchpad.cpp) claims `hid-collection:000d:0005`, a Windows
Precision Touchpad, and publishes the class `touchpad` ([touchpad.capnp](touchpad.capnp)).
[contacts.cpp](hid/contacts.cpp) finds the layout: the input report carrying the touch pad
collection's finger slots, each a logical collection with a tip switch, confidence,
contact identifier and position, then the contact count, scan time and button. It also finds
the Input Mode and Selective Reporting features, which may be anywhere in the descriptor, and
the contact count maximum and pad type. [contactdevice.cpp](hid/contactdevice.cpp) reads the
function into frames, for this driver and for [HidTouchscreen](#touchscreens).

At bind, and again after waking, the driver reads the capabilities feature, then sets Input
Mode to 3 so the device reports contacts rather than mouse motion, and sets Selective
Reporting's surface and button switches so it reports both, as Windows and Linux do. A
device without one of those features is left as it is. A device declaring two Input Mode
fields, as the XPS 13's does with one usage and a report count of two, has the first set,
as Linux's hid-multitouch sets it.

It reports frames, not motion: every contact in view with its identifier, position in device
units, whether it is touching, and whether the device judged it a finger rather than a palm.
A contact's lift is reported once, with `touching` false. In hybrid mode, where there are
more contacts than slots, a frame spans several reports: the first carries the total count
and the rest a count of zero. Frames are joined, and a partial frame interrupted by a new
count is dropped. Frame times come from the device's 16-bit scan time, which wraps every
6.5 s at 100 µs a count. A gap longer than half a wrap is measured by arrival instead.

`describe` gives the surface in device units and micrometers. The EliteBook's is 1274 × 673
units over 106 × 56 mm, five contacts, and a clickpad: pad type 0, so the whole surface is
the button. The XPS 13's Goodix pad (`27c6:0d4c`) is 3638 × 2064 units over 117.9 × 67.1 mm,
five contacts, and a clickpad.

The compositor interprets contacts as pointer input and workspace swipes; see
[Input devices](../services/windows.md#input-devices) for gesture behavior and settings.

## Touchscreens

[HidTouchscreen](hidtouchscreen/hidtouchscreen.cpp) claims `hid-collection:000d:0004`, a touch
screen, and publishes the class `touchscreen` ([touchscreen.capnp](touchscreen.capnp)). A touch
screen's contacts are laid out as a touchpad's are, in finger collections under its application
collection, without the button, and with confidence optional: a contact without it is a finger. At
bind, and again after waking, the driver reads the contact count maximum and sets Input Mode to 2,
"multiple input", where the device has one, as Linux's hid-multitouch does. It reports frames as
HidTouchpad does, and a touch must not wake the machine.

`describe` gives the surface in device units, which span the display it covers, and micrometers.
The XPS 13's (`29bd:3102`) is 32768 × 32768 units over 288 × 180 mm, ten contacts, with no Input
Mode and no confidence. Which display a touchscreen covers, and what its touches do, are the
compositor's; see [Touchscreens](../services/windows.md#touchscreens).

## Plan (proposal)

Each remaining step can be tested on the laptop on its own.

**Pinch gestures in the compositor.** Interpret changes in finger separation as zoom requests.

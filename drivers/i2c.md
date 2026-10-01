# I2C and HID over I2C

Laptop touchpads, touchscreens and some keyboards are HID devices on an I2C bus rather than
on PS/2 or USB. A touchpad reached this way reports each finger, which PS/2's emulated mouse
cannot, and that is what scrolling and other gestures need.

```text
ACPI namespace ──i2cDevices──> AmdMp2 (bus) ──publish──> I2cHid (HID over I2C)
                                   │                          │
PCI 1022:15e6 (MP2 mailbox) ───────┘          I2cDevice transport
```

Neither QEMU machine has an I2C bus. All of this is x86-64 only, since what is on an I2C
bus is described in the ACPI namespace.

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
start. HID over I2C tolerates this, and Linux runs it the same way on this hardware.

A device's `GpioInt` connection (its interrupt, as a pin of a GPIO controller) is parsed
and returned by `i2cDevices`. Nothing uses it yet.

## The AMD MP2

On Raven, Renoir and Cezanne processors the I2C buses that firmware gives to touchpads are
behind the Sensor Fusion Hub's MP2, a microcontroller. The host asks it for each transfer
through a mailbox in BAR 2 of PCI function `1022:15e6`. [AmdMp2](amdmp2/amdmp2.cpp) follows
Linux's `i2c-amd-mp2-pci.c` and `i2c-amd-mp2-plat.c`, since AMD has published no
specification.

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
auxiliary port and the touchpad's PS/2 interface on another. [I8042](i8042/i8042.cpp) does not
multiplex, so both arrive merged on its one auxiliary port.

## HID over I2C

[I2cHid](i2chid/i2chid.cpp) implements version 1.00 of Microsoft's HID over I2C protocol for
any `acpi:PNP0C50` device published with a transport. It declines one without a transport.
It:

1. Asks the ACPI service for the HID descriptor's register. The register is the answer to
   the device's `_DSM` with UUID `3cdff6f7-4267-4555-ad05-b30a3d8938de`, revision 1,
   function 1, which `Acpi.deviceSpecific` evaluates.
2. Reads the 30-byte HID descriptor, then the report descriptor it names. The report
   descriptor is parsed by `usbhid/report.cpp`, which both transports share. It reports the
   application collections and feature fields as well as input fields.
3. Sends SET_POWER (on) and RESET, waits 100 ms, and reads the input register once to take
   the reset's empty report.
4. Reads every feature report the descriptor declares and logs it.
5. Sets the digitizer page's Input Mode feature (usage 0x52) to 3, if the descriptor has
   one. A Windows Precision Touchpad then reports contacts instead of mouse movement.
6. Polls the input register every 8 ms. A report starts with its length, and zero means
   nothing was pending.

It publishes nothing. It logs the HID descriptor, the device's identity and collections, the
feature reports, and the first 200 input reports at info. The report descriptor and later
input reports are logged at debug, so run with `log=info,I2cHid=debug` to see them.

## Plan (proposal)

What remains for a touchpad that scrolls and has gestures. Each step can be tested on the
laptop on its own.

**HID devices as a layer of their own.** I2cHid becomes a bus that publishes the HID device it
reaches, with a `HidDevice` transport: report descriptor, identity, input reports, and get
and set feature. The device is published under `hid:<vendor>:<product>` and then its
application collections as `hid-collection:<page>:<usage>`. Digitizer collections come first,
since a touchpad's mouse collection is only its compatibility mode. Class drivers then claim
collections rather than transports. USB HID would later publish the same way, so a USB
touchpad needs no second driver.

**A touchpad class.** A `touchpad` device class beside `pointer`. It reports frames rather
than motion: each frame has the contacts in view (an identifier, position, whether it is
touching, and whether the device considers it a finger rather than a palm), the button, and
a scan time. Its description gives the surface's size in device units and in millimeters,
the maximum number of contacts, and whether the pad is itself the button (a clickpad). A
`HidTouchpad` class driver turns Precision Touchpad reports into frames.

**Gestures in the compositor.** The compositor turns frames into pointer motion with
acceleration based on millimeters, two-finger scrolling with momentum, tap to click, and
later pinch and swipe. Interpretation that lives in the compositor can follow settings and
can be tested with recorded frames on the build machine. Smooth scrolling needs the window
protocol to carry scroll distance in pixels, not only wheel detents.

**Every input device.** The compositor opens only `pointer/0` and `keyboard/0`. It needs to
watch each input class and read every device, with axes per device, so the stick, the
touchpad and a USB mouse all work at once.

**The GPIO interrupt.** A driver for the AMD GPIO controller (`AMDI0030`) that demultiplexes
its shared line and gives each consumer a signal for its pin, so I2cHid reads only when the
device asserts its interrupt rather than polling.

**An active-multiplexing 8042.** I8042 publishing one port per multiplexed device, so the
pointing stick is its own pointer and the touchpad's PS/2 interface is not merged with it.

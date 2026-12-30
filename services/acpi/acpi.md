# ACPI

The `Acpi` service owns the ACPI tables, the namespace and the AML interpreter.
It runs [ACPICA](../../external/acpica) on an operating system layer built on
system calls, as an ordinary service with no kernel privilege. It exists on
x86-64 only; an aarch64 machine describes itself with a
[devicetree](../devicetree/devicetree.md).

## What the kernel keeps

The kernel reads two fixed-format tables in
[firmware_tables.cpp](../../kernel/machine/pc/firmware_tables.cpp), with no
interpreter or namespace:

- The **MADT**, for the processors to start, the IO APICs to program and the
  legacy lines the firmware routed somewhere other than their numbers. The
  machine cannot come up without it, and it must be read before user space
  exists.
- The **FADT**, for the interrupt the firmware raises its events on (the SCI).
  Nothing else: powering off needs `\_S5_` from the DSDT, which requires the
  interpreter, so it is done here. A kernel panic stops with a message.

The kernel has its own reset in
[power.cpp](../../kernel/machine/pc/power.cpp), reached through `systemPower` and
independent of the FADT's reset register: the 0xcf9 reset control port, the
keyboard controller's reset pulse, then a triple fault, each falling through to
the next. It exists for machines without a working interpreter; the Power service
tries this service's `reset` first. It cannot power off, and `machinePowerOff`
returns to report that.

The RSDP comes from the EFI configuration table through `BootInfo`; see
[kernel/boot.md](../../kernel/boot.md).

## How the service is reached

The kernel's device table holds a `firmware:acpi` node whose register is the page
holding the root pointer and whose interrupt is the SCI. The Device Manager
creates both and passes them through `bind`, as for any device, so the service
declares no `interrupts` right: its line arrives with the binding. On a PC whose
loader found [firmware variables](#firmware-variables) to pass on, the node has a
second register window holding them.

Binding the line programs the IO APIC with the entry's polarity and trigger, which
the kernel takes from the MADT's override for the SCI's number: the global line it
names, and the polarity and trigger it states, level and active low where it states
none or there is no override, as Linux reads them
([sciLine](../../kernel/machine/pc/main.cpp)). A wrong polarity makes the idle line
read as asserted, and the interrupt thread's storm warning then counts every
interrupt as claimed by no event. QEMU's IO APIC ignores polarity, so only real
hardware shows it. The HP EliteBook 745 G6 states level and active low; the Dell
XPS 13 DX13260 states level and active high.

The service declares `physical-memory`, for the tables and the SystemMemory
regions AML names, `io-ports`, `processor-power`, for giving the kernel each
processor's idle states, and `power`, for suspending.

## Enumeration

The service is a bus. It walks the namespace after `AcpiInitializeObjects` (since
`_STA` has not run before then, an earlier walk would report devices the firmware
says are absent) and publishes each device with a `_HID` or `_CID` through
`DeviceManager.publish`, with the registers, ports and interrupt its `_CRS`
describes.

It is in the boot archive rather than only on the system volume because the PCI
host bridge is one of the devices it publishes, and the system disk is behind
that. The boot pass waits for its `enumerated()` as for any bus.

A PCI host bridge's `registers[0]` is its configuration space, taken from the
MCFG rather than `_CRS`, which describes what the bridge forwards, not how it is
programmed. Its size is the part of the MCFG allocation from the bridge's `_BBN`
through the allocation's last bus; mappings must not extend past that range. The
bridge's `_SEG` and `_BBN` accompany it so PciBus indexes the window from its
actual first bus. The rule is the same on both architectures: a driver claiming a
host bridge maps `registers[0]` and finds configuration space.

An `IRQ` resource descriptor names an ISA interrupt and an `ExtendedIrq`
descriptor names a global system interrupt. They match only where the MADT
publishes no override, so the service applies the overrides itself.

A device whose `_CRS` holds an `I2cSerialBus` connection is not published. It has
no registers, only an address on another device's bus, and its driver needs a
transport from that controller's driver, which asks `i2cDevices` and publishes it.
The connection and any `GpioInt` interrupt are reported with the controller's path
resolved to an absolute one. See [drivers/i2c.md](../../drivers/i2c.md).

## PCI functions

PCI functions are PciBus's to publish, but some of what their drivers need is in the
namespace: the device firmware describes a function with, by its `_ADR`, which holds its
methods and names the devices on its bus, as an I2C controller's does; and where its
interrupt pin is routed. `pciFunction` answers both for a function by segment and
requester ID ([pci.cpp](pci.cpp)).

It finds the host bridge with the function's `_SEG` whose `_BBN` is at or below its bus,
then walks down the bridges firmware numbered, reading each one's secondary and
subordinate bus numbers from configuration space, and at each level looks for the child
whose `_ADR` names the bridge (or, last, the function), as Linux matches a function to its
companion. A function's `_ADR` may name every function of its device (0xffff). The namespace
need not describe the whole way: nodes stop where firmware stopped describing bridges, and
the path is empty when the function itself is not described.

A pin (1 for INTA to 4 for INTD) is routed by the nearest bridge whose `_PRT` has an entry
for it: the function's own bus first, then each bus above, the pin swizzled through each
bridge as a PCI-to-PCI bridge routes it (rotated by the device number below the bridge,
then looked up as the bridge's own pin). An entry names a global system interrupt, which is
level-triggered and active low, or a PCI interrupt link device, whose current setting from
its `_CRS` is taken with its own trigger and polarity (an ISA interrupt through the MADT's
overrides). A link with no interrupt set is reported unrouted: the service does not choose
one from `_PRS` and `_SRS` it, which no machine here has needed.

PciBus asks for every function that has a pin and neither MSI nor MSI-X, and publishes the
route as the function's interrupt; see
[drivers/README.md](../../drivers/README.md#wired-lines). It asks through a channel the
service publishes each host bridge with as its transport, speaking `PciHostBridge`, which
answers `pciFunction`'s question within the bridge's segment and nothing else. It cannot open
`firmware/0`: it is in the boot archive, and opening a device by name needs the catalog of
declared use, which is on the system volume behind the bridge. A call that arrives before the
command thread starts, at the end of enumeration, waits for it. The suite's `evaluateAcpiObject`
checks q35's LPC bridge is described and its INTA routed through a link. On the Dell XPS 13
DX13260 the LPSS I2C functions 00:19.0 and 00:19.1 raise INTA and INTB, which the host
bridge's `_PRT` routes directly to lines 20 and 21, as Linux found them.

## The operating system layer

[acpi_os.cpp](acpi_os.cpp) differs from a kernel implementation in four
significant ways.

**Mappings are cached and never released.** There is no direct map in user
space, so every physical access needs a `pagesetCreatePhysical` and a `Vmar` map.
ACPICA accesses single registers by physical address, one call each, so without a
cache each register access would cost two system calls. ACPI describes a bounded
set of windows, so keeping them is cheaper than tracking their last use.

**Locks and semaphores are pthreads over futexes.** Nothing here runs in
interrupt context, so there is no protection level to raise.

**`AcpiOsExecute` queues rather than running.** ACPICA expects global event and
notify work to run later, not inside the call, where the caller holds the
interpreter the callback needs.

**Configuration space uses ECAM, not `0xcf8`/`0xcfc`.** The port pair is an
address write followed by a data access, and PciBus uses the same configuration
space through the same window; two processes interleaving port pairs would read
each other's registers.

A fatal AML error ends this service, not the machine. The symptom is that the
service dies mid-walk, `enumerated()` never arrives, and the boot waits rather
than failing.

## Threads

This service uses threads, all in [worker.cpp](worker.cpp). Everything through
the namespace walk runs on the executor thread; `startEventDelivery` starts the
other threads once the service is otherwise idle.

- The **interrupt thread** binds the SCI to a port, handles whatever arrived before
  it did, and waits. The kernel masks the line when it fires and the acknowledgement
  unmasks it, so nothing arrives twice while the handler runs and nothing raised
  meanwhile is lost. ACPICA's handler is the one a kernel would call in interrupt
  context; running it on a thread, as Linux does, is something ACPICA tolerates.
- The **command thread** runs every RPC call against the interpreter, one at a
  time in request order; see [The interface](#the-interface).
- Two **worker threads** drain `AcpiOsExecute`'s queue.
  `AcpiOsWaitEventsComplete` waits until the queue is empty and nothing is in
  flight; before the workers exist it runs the queue inline, which covers
  bring-up.

ACPICA's own locks and semaphores make it safe across these threads.

General purpose events are enabled after the walk, since `_PRW` methods map
events to devices and evaluating one against a partial namespace gives wrong
results. First the event each present device's `_PRW` names is set up with
`AcpiSetupGpeForWake` ([sleep.cpp](sleep.cpp)), which marks it as a wake event;
then `AcpiUpdateAllGpes` enables every event with an `_Lxx` or `_Exx` method that
is not one, as the ACPI specification asks and Linux does. A wake event says a
device asks to wake, often a PCI function's PME, which stays signaled until a
driver clears the function's PME status. None here does, so a level-triggered one
left enabled fires again as soon as its method returns, keeping the interrupt
thread and the workers busy while logging nothing. The buttons' and lid's events are the exception, enabled at runtime as well with
`AcpiEnableGpe`, as Linux does, since the same event reports a press or the lid
while the machine runs.

The interrupt thread counts interrupts, and the events each one dispatched, over
one-second windows. A window with at least a thousand logs a warning naming the
events and how many interrupts no event claimed, at most once a minute; see
[worker.cpp](worker.cpp).

The power and sleep buttons are requested by name
when the FADT declares them fixed events, since fixed events are not GPEs and
ACPICA disables one that arrives with no handler. A button the FADT marks as a
control-method device arrives through the namespace and GPE path instead, where
nothing handles its notification yet: the global event handler logs it, and
`watch` does not report it.

The headless test harness exercises delivery. Its attached `USBTEST` fixture
tells the suite that `tools/run.py` is watching; the suite then waits in `watch`,
logs `ACPI-EVENT power-button`, and the harness has QEMU raise the event through
QMP. This covers the whole path: the line, the interrupt thread, the interpreter,
the handler that counts the press, and the wake through the executor's port. The
test gives up after ten seconds rather than waiting for the boot timeout, so the
failure names the step reached. The Power service suspends the machine for the
press ([power.md](../power.md#the-buttons)), and the test then waits for that to
finish. Runs on physical hardware skip it, since nothing
can synthesize the press.

## The interface

Callers use [acpi.capnp](acpi.capnp). The service registers under the class
`firmware`, so callers that declare `devices:firmware` open `firmware/0` through
the `DeviceRegistry`. The service's own name, `driver.acpi`, belongs to the Device
Manager, where it implements `DriverProvider`.

`evaluate` returns what a namespace object produced: an integer, a string, a
buffer, or a nested package of those. It is a diagnostic that returns the
firmware's raw result, so a caller would need to know, for example, that `_BST`'s
third element is the remaining capacity. Device classes worth querying get their
own methods, with the decoding written once; `evaluate` is for inspection and
for what has no method yet.

The firmware chooses lengths and a message must fit in a channel, so buffer
sizes, element counts and nesting depth are bounded. Values past a bound are
refused rather than truncated, since a partial buffer read as complete is worse
than an error. A value that names an object rather than holding one (a reference,
processor or power resource) is returned as `other` with its type, so one unusual
element does not fail its package.

`deviceSpecific` evaluates a device's `_DSM` with a UUID, revision and function
and no package argument, which is how HID over I2C finds its descriptor. It
takes the UUID as text and converts it to the byte order `ToUUID` produces.

`pciFunction` describes a PCI function the namespace may describe; see
[PCI functions](#pci-functions).

`table` returns a firmware table by signature and instance, header included, as
`AcpiGetTable` finds it, copied into a pageset, since a table can be larger than a
message. AmdGpu reads its video BIOS from `VFCT` this way.

`variable` returns a UEFI variable by name and vendor GUID, from those the loader
passed on; see [Firmware variables](#firmware-variables).

`powerOff` and `reset` never reply, since the caller is gone before a reply could
be written. Before acting, each waits for the Logger to write the line saying so,
which a [kept log](../../kernel/boot.md#the-kept-log) then ends with, and tells the
kernel with `systemPower(kStopping)`, which stops the hardware
[watchdog](../../kernel/watchdog.md#the-hardware-watchdog) before it can reset or
turn back on a machine that stopped on purpose. `watch` replies when an event has occurred that the caller has not
seen, with a count so a slow caller learns it missed some. The service acts on
none of these events itself; it only reports them.

No call but `variable`, which reads a copy made while binding, runs on the
executor. Each is passed to a command thread that owns the interpreter, which hands the caller back through a
[`Delivery`](../../library/executor.md#other-threads) when it finishes, so the
caller resumes on the executor. `watch` waits the same way for the interrupt
thread. Control methods may sleep or wait on an Embedded Controller, which an RPC
loop must not do.

`suspend` replies once the machine has woken; see [Suspending](#suspending).

`powerOff` and `reset` are called only by the Power service, which decides the
shutdown order. Both are tested: a headless test run ends by stopping the
machine, and the harness checks for the QMP event QEMU raises when the register
write lands. See [services/power.md](../power.md).

## Firmware variables

Some drivers read settings the machine's maker keeps in UEFI variables, as Intel's
Wi-Fi reads its transmit power limits. The kernel's
[runtime service calls](../../kernel/boot.md#runtime-services) reach only the
boot variables and a panic's text, so the PC's
[loader](../../kernel/machine/pc/efi/loader.cpp) reads the variables before it
leaves boot services: every variable of the vendors `kPassedVendors` names, which
are Intel's connectivity vendors for Wi-Fi, for both radios, and for Bluetooth, and Cirrus
Logic's, for its amplifiers' calibration.
It copies each into pages of their own, in the layout
[firmware_variables.h](../../common-include/desktop/firmware_variables.h) gives,
and names them in `BootInfo`. The kernel keeps those pages for the life of the
system and publishes them as the `firmware:acpi` node's second register window;
the service copies them while binding and answers `variable` from that copy.

What a driver reads is therefore the variable as the machine started, and only of
those vendors: a variable of any other vendor, or one on a machine that did not
start through the loader, returns `kNotFound`. A value larger than 4 KB, or a
name that is not printable ASCII, is skipped. A variable written at runtime by
another system cannot appear until the next boot.

The test media's variable store holds one variable of Intel's Wi-Fi vendor, which
[meson.build](../../meson.build) adds with
[uefivars.py](../../tools/uefivars.py), and the suite's `evaluateAcpiObject`
reads it back.

## The Embedded Controller

[ec.cpp](ec.cpp) handles the only device ACPICA does not drive itself. An
Embedded Controller is a microcontroller behind two I/O ports, reached by AML
through an operation region in the `EmbeddedControl` address space; ACPICA parses
such regions but cannot satisfy them. The handler is in this service rather than
in a driver bound to `acpi:PNP0C09`, since such a driver would be on the wrong
side of the interpreter that needs it.

It is installed between `AcpiEnableSubsystem` and `AcpiInitializeObjects`,
because an `_INI` method may access the controller. The controller is found by
hardware ID rather than by the enumeration walk, which happens later.

Transactions are serialized by a mutex, since the handler runs on whichever
thread holds the interpreter and interleaved transactions would read each
other's bytes. A transaction that has not finished within a second fails,
returning an error to the calling method rather than hanging its thread.
Transactions poll the status register rather than waiting for the controller's
general purpose event.

The controller raises that event at every step of a transaction (output buffer
full, input buffer empty) as well as when it has a query, so each byte AML reads
through it produces several events. The handler acts only when the status
register's `SCI_EVT` bit shows a query. The query is queued rather than handled
in place; the query byte is read under the lock, and the `_Qxx` method it names
runs after the lock is released, since that method will likely need its own
transaction. With `log=info,Acpi=debug`, each event and each `_Qxx` is logged.

Neither QEMU machine has an Embedded Controller, so there the search finds
nothing and the handler is never installed. It has run on one AMD laptop, whose
battery readings go through it. The ECDT, which allows using a controller before
the namespace is ready, is not read.

## Batteries and the AC adapter

[battery.cpp](battery.cpp) decodes control-method batteries and the AC adapter.
Batteries are found by `PNP0C0A` and the adapter by
`ACPI0003`, by hardware ID like the Embedded Controller, but after
`AcpiInitializeObjects`, since `_STA` decides whether a bay holds a battery.

`batteries` reads `_BIX` where the firmware provides it and `_BIF` otherwise.
They hold the same fields in different positions: `_BIX` adds a revision first
and six fields in the middle, so every index past the low-capacity warning
differs by seven. A package shorter than its claimed revision requires is
rejected rather than partially read, since later fields would be read from the
wrong indices.

Three things are reported rather than resolved. Firmware may set both `_BST`'s
discharging and charging bits, and they are passed on as read. The capacity unit
is the firmware's choice and is passed with the figures, since mWh and mAh are
not interchangeable. A battery whose last full charge is unreported has a
percentage of 255, which **callers must show as no reading, not as empty**. The
time remaining is zero when the firmware reports an unknown rate, for the same
reason: a figure derived from an unknown rate would be misleading.

Changes arrive as notifications (`0x80` for readings, `0x81` for the description)
and are reported through `watch` as `batteryChanged` without naming the device,
since callers reread all of them. ACPICA passes notifications to
`AcpiOsExecute` rather than running them in the interrupt handler, so the handler
runs on a worker thread, not the one holding the interpreter.

Neither QEMU machine has a battery or AC adapter, so there the search finds
nothing and no notify handlers are installed. The decoding has run on one AMD
laptop. The suite's `readAcpiBatteries` works on either: it checks the rules
`Battery` in [power/power.capnp](../power/power.capnp) sets for a reading (a
percentage of at most 100 or exactly 255, no percentage without a last full
charge, no time without a rate, no figures for an empty bay) and logs each
reading. Whether the figures match the actual battery must be checked from the
log.

A battery's cycle count is `_BIX`'s alone, and zero when the firmware has only `_BIF`
or does not know it.

## Temperatures and fans

[sensors.cpp](sensors.cpp) reads what the firmware measures, for the service's
`sensors` device ([drivers/sensors.md](../../drivers/sensors.md)). Nothing is looked
for until the first call, on the command thread, as for the batteries.

**Temperatures** are every present object with a `_TMP`: thermal zones, and the
thermistors some machines describe as ordinary devices. Each is called what its
`_STR` says, or by its name in the namespace. `_CRT` is its critical temperature, and
`_PSV`, or `_HOT` where that gives none, its high one. A reading at or below 0 °C is
left out, since that is what a sensor the controller has not read yet says.

A zone's notification `0x80` says its temperature crossed a threshold, and is answered
by evaluating `_TMP`, on a worker thread. On the HP EliteBook 745 G6 the `CPUZ` and
`BATZ` zones move the window their Embedded Controller watches from inside `_TMP`, so
without that the window stays where it was and the controller says nothing more.
`0x81` says the trip points moved, and the next call reads them again. The handlers are
installed by the first call, so on a machine nobody has asked, the window stays where
`_REG` left it.

**Fans** are looked for three ways, stopping at the first that finds one:

1. The standard's, a `PNP0C0B` device with `_FST`.
2. HP's on the EliteBook 745 G6, whose methods `\_TZ.GFRM` and `\_TZ.GTRM` work out the
   fan's speed, and the one its controller is aiming for, from the controller's
   registers.
3. Dell's on the XPS 13 DX13260, whose WMI method `WMDM` passes four registers to the
   firmware's system management mode, with the functions Linux's `dell_smm_hwmon` uses.
   A fan's fastest nominal speed says whether speeds are in RPM or in units of 30.

System management mode stops every processor while it runs, so fan speeds are kept for
two seconds. How long Dell's questions took at the first call is logged.

Neither QEMU machine has a `_TMP` or a fan. The temperatures and Dell's fan have been
read there from a table added with QEMU's `-acpitable`, with a thermal zone, sensors as
devices and a `WMDM` like the XPS 13's (2026-12-06). Neither laptop has been tried, nor
any notification, nor the standard's and HP's fans.

## Brightness keys

[video.cpp](video.cpp) follows the ACPI video extension. Before event delivery
starts, it finds every method named `_BCM` and watches the device holding it, a
display output, and that output's parent, the video bus, with a notify handler.
It then evaluates `_DOS(4)` on each bus that has `_DOS`, telling the firmware to
notify rather than change the brightness itself, as Linux's `acpi_video` does on
firmware answering `_OSI` for Windows 8 or later. `_DOS` runs AML, which is why
this happens while the executor still holds the interpreter.

A notification `0x86` (or `0x85`, cycle) on an output is reported through `watch`
as `brightnessUp`, and `0x87` as `brightnessDown`. The service does not change the
brightness; the compositor does, through the display. Every notification reaching a
watched device is logged at info, including the bus's output switching and, on AMD
machines, the ATIF request `0xD0` on the GPU's device.

Neither QEMU machine has `_BCM`, so there nothing is watched. On the HP EliteBook
745 G6, `_BCM`'s output is `\_SB.PCI0.BUSA.GFX0.LCD`, and its AML raises `0x86`
and `0x87` only from the HP WMI methods `SHKF` and `GHKF`; no Embedded Controller
query does. Its brightness keys arrive as keyboard codes instead; see
[Brightness](../windows.md#brightness).

## Dell's microphone mute key

The Dell XPS 13 DX13260's key for muting the microphone sends no keyboard code. The Embedded
Controller's query `_Q84` notifies the WMI device `AMW0` with `0xD0`, and `_WED` then gives what
happened. [dellkeys.cpp](dellkeys.cpp) looks through every `PNP0C14` device's `_WDG` for the GUID
of Dell's event, watches the device that has it for the notification that entry names, and tells
the firmware so through `WExx` where it has that method, as Linux's WMI core does. The search runs
on a worker thread once events are delivered, since this laptop's `_WDG` sleeps for half a second.

`_WED` gives 16-bit words, one record after another, each a count of the words after it, a type and
codes. Code `0x150` in a record of type 0 (one key) or `0x10` (several) is the microphone mute key,
which is reported through `watch` as `microphoneMute`; the Compositor
[acts on it](../windows.md#the-microphone-mute-key). Anything else is logged at debug.

## Processor idle states

[processor.cpp](processor.cpp) finds the processors, both `Processor` objects
(named by their processor ID) and `ACPI0007` devices (named by `_UID`). It first
declares to each processor the capabilities Linux declares on x86, through its
`_OSC` (Intel's processor UUID) or, lacking one, `_PDC`: idle states by `MWAIT`
and `HLT`, performance states through the model-specific register, throttling,
and collaborative performance where the processor has HWP, leaving out the
`MWAIT` states on a processor without `MONITOR` and `MWAIT`. Firmware decides
from them what `_CST` and `_PSS` return; one info line reports the value. It
then reads each processor's `_CST` and passes the states to the kernel with
`systemIdleStates`. It runs once, before event delivery starts, while this thread
still holds the interpreter. How the kernel uses the states is in
[kernel/idle.md](../../kernel/idle.md).

Each `_CST` entry's register says how to enter the state:

- Functional fixed hardware with class 2 is `MWAIT` with the address as its hint,
  and class 1 is `HLT`.
- SystemIO, for C2, is a byte read from that port.
- Any other C1 is `HLT`.

C3 entries need the bus master arbitration the FADT describes, which the kernel
does not do, so they are skipped and logged at debug, except one kind: on an
Intel processor, a C3 by `MWAIT` whose register's access size does not ask for
bus master avoidance (bit 1), which needs nothing done about bus masters, as
Linux's `intel_idle` takes it. C2 in any other address space is skipped too.
States are ordered by exit latency. A table that would start with a port read
gets `HLT` in front. A processor whose `_CST` gives only one state is left
halting. If the kernel refuses a table because the processor cannot use `MWAIT`
as it needs, the service retries with those states as `HLT`. One info line
reports what was given, such as `Gave 8 processor(s) idle states: mwait 0, 1 us;
port read 0x414, 400 us.`

Neither QEMU machine has `_CST`, so there nothing is given. On the HP EliteBook
745 G6, `_CST` is in the SSDT `AMD CPU`, static and the same for all eight
processors: C1 by `MWAIT` hint 0 with 1 µs latency, and C2 by reading port
`0x414` with 400 µs latency. On the Dell XPS 13 DX13260 (Core 5 320), `_CST`
fills in its `MWAIT` hints only once `_OSC` has declared C2 and C3 by functional
fixed hardware; it then gives C1 by hint 0 at 1 µs, C2 by hint 0x21 at 127 µs and
a C3-type state by hint 0x60 at 1048 µs, as Linux read it. Before the
declaration every state asked for hint 0.

## Processor performance states

The same file then reads each processor's `_PCT`, `_PSS` and `_PPC` and passes
them to the kernel with `systemPerformanceStates`. How the kernel uses them is in
[kernel/performance.md](../../kernel/performance.md).

- Only a `_PCT` whose control register is functional fixed hardware is used. Its
  address is the model-specific register the kernel writes, and the kernel
  decides whether it will.
- From each `_PSS` entry, the frequency, power and control value are kept. A
  `_PSS` with a malformed entry gives no states, and more than eight are cut to
  eight.
- An absent `_PPC` allows every state.

Each processor that took its states is watched for notification `0x80`. The
handler runs on a worker thread, reads `_PPC` again, gives the same states with
the new limit, and logs the new fastest frequency. One info line reports what
was given, such as `Gave 8 processor(s) performance states: 2100, 1700, 1400
MHz, the fastest allowed 2100 MHz.`

Neither QEMU machine has `_PSS`. On the HP EliteBook 745 G6, `_PCT` names AMD's
P-state control MSR, `0xc0010062`, and `_PSS` lists 2100, 1700 and 1400 MHz with
control values 0 to 2.

## The lid

[lid.cpp](lid.cpp) finds the first `PNP0C0D` lid before event delivery starts and
installs a device-notify handler. Notification `0x80` reports `lidChanged` through
`watch`; it does not evaluate AML on the notification worker. The `lid` call reads
`_LID` on the command thread: zero is closed, any nonzero integer is open. With
no lid or a failed evaluation, `present` is false and the caller retains its
previous state. Each answer also carries how many times the machine has woken from
a suspend, counted on the command thread as `suspend` returns. Multiple lids and display-specific lid routing are not supported.

The Compositor consumes the state for [display blanking](../windows.md#display-blanking),
and the Power service for [suspending on lid close](../power.md#the-lid). Neither QEMU
machine has a lid; physical close/open delivery requires laptop validation.

## The wireless button

[wirelessbutton.cpp](wirelessbutton.cpp) finds, before event delivery starts, every
device Linux's `wireless-hotkey` driver binds (`HPQ6001`, `WSTADEF` and `AMDI0051`)
and installs a device-notify handler on each. Notification `0x80`, the key that turns
the radios off and on, is counted, logged at info and reported through `watch` as
`wirelessButton`. Since `watch` reports only the latest event, the `wirelessButton`
call returns the count, and a caller acts on its change after each `watch` reply; a
press is then neither lost to another event nor taken for a new one when it predates
the caller. The firmware changes nothing itself; the
[wireless service](../../drivers/wireless.md#turning-the-radio-off) turns Wi-Fi off or on.

On the HP EliteBook 745 G6 the device is `\_SB.WLBU`. Its `_STA` reports it present
only when `_OSI` answers Windows 8 or later, which ACPICA's does; otherwise the
firmware's `_E02` sends the key to HP's WMI device instead, which nothing here reads.
The key also sends the PS/2 code `e0 78`, which the keyboard driver drops. The key
reached the service on the laptop on 2026-10-06. Neither QEMU machine has such a device.

The device's `WLED` method looks like the key's light: it passes its argument to the
firmware's SMI handler (`SSMI` 0xEA90), which nothing documents. Calling it with 1
while Wi-Fi was off and 0 while it was on changed nothing on the laptop (2026-10-06),
and the light stays lit throughout, so it is not called. `_STA` also marks every radio
on in `\WDDA`, the radio table HP's WMI reports, which may be what the light follows.

## The Intel HID event device

[hidevents.cpp](hidevents.cpp) finds, before event delivery starts, every device
Linux's `intel-hid` driver binds (`INT33D5`, `INTC1051` through `INTC10CC`, and
`INTC10F1`), installs a device-notify handler on each, and calls the device's
`HDSM` with 1 where it has one, telling the firmware a driver listens, as Linux
does. Notification `0xce`, the power button pressed, is logged at info and reported
through `watch` as `powerButton`, as a fixed power button is; `0xcf`, its release,
is dropped. A HID event (`0xc0`), whose code `HDEM` returns, and anything else are
logged at debug and handled no further.

On the Dell XPS 13 DX13260 the device is `\_SB.HIDD` (`INTC10F1`), present when
`_OSI` answers Windows 8.1 or later and firmware enables it. The FADT declares no
fixed power button; the Embedded Controller's query `_Q10` notifies `HIDD` with
`0xce` and `_Q11` with `0xcf`. Neither QEMU machine has such a device.

## Suspending

[sleep.cpp](sleep.cpp) implements `suspend`, on the command thread, which holds the
interpreter. The Device Manager calls it once every device is suspended; the order
around it is in [services/power.md](../power.md#suspending).

`sleepState` says first how the machine sleeps, which the Device Manager asks
before it suspends anything, so drivers know. Firmware whose FADT sets the Low
Power S0 Idle flag sleeps by suspending to idle and is taken not to offer S3,
whatever `\_S3_` says: the Dell XPS 13 DX13260's DSDT hard-codes `\_S3_` on, and
Linux's S3 there never woke. `sleep=idle` on the boot command line suspends to
idle on any machine, which is how QEMU tests it. Otherwise the machine suspends
to RAM if `AcpiGetSleepTypeData` reads `\_S3_`, and cannot sleep without it;
`suspend` then fails with `kNoCall`.

### To RAM

1. `\_S3_` is read for the sleep type values.
2. The wake devices are armed: every lid (`PNP0C0D`) and power and sleep button
   device (`PNP0C0C`, `PNP0C0E`) whose `_PRW` names an event that can wake from S3,
   and a device for each PCI function in `wakers`, which its bus has armed to signal
   a PME ([drivers/README.md](../../drivers/README.md#waking-the-machine)). A
   function's device is found from a host bridge (`PNP0A08` or `PNP0A03`) with its
   segment, by the `_ADR` of each bridge whose bus range, read from its
   configuration space, holds the function's bus, and then of the function. The
   deepest of those whose `_PRW` can wake from S3 is armed, since firmware often
   gives a PCI Express function's event to its root port, as Linux looks for one; a
   function with none is logged. Each event, set up for waking at startup (again
   here for a device that was absent then), is given its wake mask, and the device
   is told with `_DSW(1, 3, 3)`, or `_PSW(1)` where there is no `_DSW`, as Linux
   does. The power resources a `_PRW` lists are not turned on. Only the buttons' and
   lid's events have a runtime enable, which waking restores.
3. `AcpiEnterSleepStatePrep` runs `_PTS`.
4. `AcpiEnterSleepState` disables every event but the wake ones, writes the sleep
   type to PM1 control without the enable bit, and calls `AcpiOsEnterSleep` with
   the values that would enter the state. For S3 that calls the kernel's
   `systemSuspend` with them, since the kernel has to save every processor's state
   before the write and so must make it itself; `AE_CTRL_TERMINATE` then tells
   ACPICA the write is done. See [kernel/suspend.md](../../kernel/suspend.md). For
   S5, ACPICA writes the registers itself.
   Once the machine wakes, `Woke with ...` logs the wake sources PM1 status sets
   (the power and sleep buttons, the clock's alarm, PCI Express wake) and every
   general purpose event still signaled, naming the device of each armed one. It is
   read before `_WAK`, which on the HP EliteBook 745 G6 clears the PCI Express wake
   status. An event signaled is not proof it woke the machine: a PME stays signaled
   until PciBus clears it, so one raised as the machine was already waking shows too.
5. Whether or not the machine slept, `AcpiLeaveSleepStatePrep` and
   `AcpiLeaveSleepState` run `_WAK` and bring the runtime events back. `SCI_EN` is
   set in between, for firmware that wakes with ACPI mode off and would otherwise
   deliver no event again.
6. The wake devices are disarmed, and watchers are told `resumed`.

A button the FADT declares a fixed event needs no arming: its enable bit stays set
through the sleep, and the press that wakes the machine is cleared by
`AcpiLeaveSleepState` rather than reported.

### To idle

Suspending to idle runs no `_PTS` or `_WAK`, as Linux runs none: the machine
stays in S0 and the firmware is told through the LPS0 device instead.

1. The wake devices are found as for S3, from any `_PRW`, since every one can
   wake from S0, and armed the same way with `_DSW(1, 0, 3)`. Their events are
   also enabled, since no sleep state switches ACPICA's events over; the events
   the machine runs with stay enabled too, and end the sleep briefly when they
   fire, where Linux disables them.
2. The LPS0 device (`INT33A1`, or `PNP0D80`) is told, by the functions its `_DSM`
   supports under Intel's UUID and Microsoft's, in Linux's order: display off,
   Microsoft's modern standby entry, then entry. Before that the LPIT's residency
   counters in memory, such as the PMC's `SLP_S0` counter, are read, and the
   [power management controller](#the-power-management-controller) told to ignore the
   devices' latency limits.
3. The kernel's `systemSuspendToIdle` suspends the machine
   ([kernel/suspend.md](../../kernel/suspend.md#suspending-to-idle)), leaving
   unmasked the SCI's line and the wired lines of the devices that asked to wake
   it, which the Device Manager passes (the i8042's, for a keyboard).
4. When it returns, an interrupt from a device line ends the sleep. The SCI ends
   it only for a reason to stay awake: the service waits for the interrupt thread
   to handle the interrupt and for the queries and notifications it starts to run,
   then stays awake for a press of the power or sleep button, as a fixed event or
   the Intel HID device's `0xCE`, a device's wake notification (`0x02`), or the lid
   opening. Anything else, such as a battery's report, suspends again.
5. The LPS0 device is told the reverse (exit, Microsoft's modern standby exit,
   display on), the wake devices are disarmed, and the log says how long the
   machine slept, how often it woke, what woke it last, and what share of the
   sleep the package spent in each of its idle states, the least any core was
   powered down, and the share each LPIT counter counted, which says how far the
   platform got toward S0ix. It also gives the average draw of the package, where the
   processor has [energy counters](../../kernel/energy.md), and what the battery gave
   up, where one was discharging, which covers the whole machine. A battery's gauge
   moves in steps, of 10 mWh on many, so that figure needs a long sleep. Both take in
   the moments awake between two waits. Each firmware event that ended a wait without
   ending the sleep is logged as it happens, by its general purpose event and the
   Embedded Controller's query.

#### The power management controller

Intel's power management controller (PMC) lets the platform into S0ix once the
processor package is in its deepest state and everything else it waits for is off.
[pmc.cpp](pmc.cpp) finds its registers from the address of the LPIT's `SLP_S0`
counter, and uses them only on Wildcat Lake (the Dell XPS 13 DX13260), since which
block each counter is for differs between chipsets. Around a suspend to idle it does
what Linux's `intel_pmc_core` does and logs what that shows:

- **Latency limits.** A device says how long it can wait for memory (PCI Express's
  LTR, and its like on the chipset's own links), and a short limit keeps the package
  out of its deep states. They are logged, and all but the management engine's are
  ignored until the machine wakes: nothing is using a suspended device.
- **Blockers.** The controller counts how long each thing S0ix waits for held it up.
  After the sleep the log names those that did throughout (95% of it or more) and
  those that did for part of it, by Linux's names without their `_STS`. A shallower
  S0ix state needs fewer of them off, so some that are named block only the deepest.
  In an 11233 s sleep the package spent in C10 they counted 27%, which fits their
  wrapping after 2^28 counts, 8187 s (*inferred*), so a longer sleep's shares are short.
- **Powered blocks.** The controller says which of the chipset's blocks are powered
  down. The log names those that are not just before the first wait, and those that
  changed just after the last, by Linux's names. The machine is awake for both, so a
  block that is always listed, as many are under Linux too, holds nothing up by
  itself. The list is for comparing a sleep the package spent in C2 with one it spent
  in C10.

On the XPS 13 it found no latency limit, and no blocker in a 355 s sleep the package
spent in C2 but eighteen throughout a 213 s one it spent in C10 (2026-12-06;
[xps13-proposal.md](../../drivers/xps13-proposal.md#sleep)). So the blockers seem to be
counted only once the package is in its deepest state (*inferred*). QEMU has no such
controller.

The QEMU q35 machine has `\_S3_` and a fixed power button, and no lid, and no
LPS0 device or LPIT, so with `sleep=idle` it suspends to idle telling the
firmware nothing. Its
namespace gives its xHCI and host bridge no `_PRW`, so a function asked to wake would
only be logged, though PciBus asks for none: QEMU's xHCI cannot signal a PME from D3. On the HP
EliteBook 745 G6 the DSDT has `\_S3_`, and Linux reported S0, S3, S4 and S5
supported.

## Not implemented

- Cooling. A thermal zone's passive and active trip points (`_PSV`, `_ACx`) are
  reported and nothing is done at them, nor at `_CRT`: the firmware runs the fans and
  the hardware slows and stops the processor.
- Sleep states other than S3 and S5: S1 and S2, which no machine here needs, and S4,
  which needs the kernel to write memory to disk.
- Choosing an interrupt for a PCI interrupt link device with none set (`_PRS`, `_SRS`).
  See [PCI functions](#pci-functions).

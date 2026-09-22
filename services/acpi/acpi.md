# ACPI

The `Acpi` service owns the ACPI tables, the namespace and the AML interpreter.
It is [ACPICA](../../external/acpica) with an operating system layer written on
system calls, running as an ordinary service with no kernel privilege. It exists
on x86-64 only; the aarch64 boards here describe themselves with a devicetree the
kernel reads.

## What the kernel keeps

Two fixed-format reads, in
[firmware_tables.cpp](../../kernel/machine/pc/firmware_tables.cpp), with no
interpreter and no namespace:

- The **MADT**, for the processors to start, the IO APICs to program and the
  legacy lines the firmware wired somewhere other than where their numbers say.
  The machine cannot come up without this and it has to happen before user space
  exists.
- The **FADT**, for the interrupt the firmware raises its own events on. Nothing
  else: turning the machine off needs `\_S5_` out of the DSDT, which is the
  interpreter's and so is here. A panicked kernel stops with a message, which is
  what it did before any of this.

The kernel has a reset of its own, in
[power.cpp](../../kernel/machine/pc/power.cpp), reached through `systemPower` and
independent of the FADT's reset register: the 0xcf9 reset control port, the
keyboard controller's reset pulse, then a triple fault, each falling through to
the next. It exists for a machine with no working interpreter, and the Power
service tries this service's `reset` first. It cannot turn the machine off, and
`machinePowerOff` returning is how it says so.

The RSDP comes from the EFI configuration table through `BootInfo`; see
[kernel/boot.md](../../kernel/boot.md).

## How the service is reached

The kernel's device table holds a `firmware:acpi` node carrying the page the root
pointer is on as its register and the SCI as its interrupt. The Device Manager
mints both and hands them over through `bind`, exactly as for any other device.
That is why the service declares no `interrupts` right: the line it needs arrives
with the binding.

The service declares `physical-memory`, for the tables and for the SystemMemory
regions AML names, and `io-ports`.

## Enumeration

The service is a bus. It walks the namespace after `AcpiInitializeObjects` --
`_STA` has not run until then, and a walk before it reports devices the firmware
would have said were not there -- and publishes each device carrying a `_HID` or
`_CID` through `DeviceManager.publish`, with the registers, ports and interrupt
its `_CRS` describes.

It is in the boot archive rather than only on the system volume because
everything is behind it: the PCI host bridge is one of the devices it publishes,
and the disk the volume is on is behind that. The boot pass waits for its
`enumerated()` the way it waits for any bus.

A PCI host bridge's `registers[0]` is its configuration space, from the MCFG
rather than from `_CRS` -- `_CRS` describes what the bridge forwards, not how it
is programmed. Its size is the part of the MCFG allocation from the bridge's
`_BBN` through the allocation's last bus; mappings must not extend past that
range. The bridge's `_SEG` and `_BBN` accompany it so PciBus indexes the window
from its actual first bus. That makes one rule on both machines: a driver that
claims a host bridge maps `registers[0]` and is looking at configuration space.

An `IRQ` resource descriptor names an ISA interrupt and an `ExtendedIrq` one
names a global system interrupt. They are the same number only where the MADT
published no override, so the service applies those overrides itself; it has the
tables anyway.

## The operating system layer

[acpi_os.cpp](acpi_os.cpp) differs from a kernel one in four places that matter.

**Mappings are cached and never given back.** There is no direct map in user
space, so every physical access is a `pagesetCreatePhysical` and a `Vmar` map.
ACPICA reads and writes single registers by physical address, one call each, so
without a cache that is a pair of system calls per register access. What ACPI
describes is a bounded set of windows, so holding them costs less than deciding
when the last user of one has gone.

**Locks and semaphores are pthreads over futexes.** User space cannot create a
kernel semaphore and does not need to: nothing here runs in interrupt context, so
there is no protection level for a lock to raise.

**`AcpiOsExecute` queues rather than running.** ACPICA hands over global event and
notify work expecting it to happen later; what it does not expect is for it to
happen inside the call, where the caller holds the interpreter and the callback
wants it.

**Configuration space is ECAM, not `0xcf8`/`0xcfc`.** Those are an address
register and a data register written one after the other, and PciBus reaches the
same space through the same window; two processes interleaving that pair would
each read the other's register.

A fatal AML error ends this service rather than the machine. That is the right
cost, and it is worth knowing what it looks like: the service dies mid-pass,
`enumerated()` never arrives, and the boot waits rather than failing.

## Threads

This is the one service with any, and [worker.cpp](worker.cpp) holds all of them.
Everything up to and including the namespace walk runs on the executor thread;
`startEventDelivery` is where that stops being true, and it is called once the
service is otherwise idle.

- The **interrupt thread** binds the line to a port and waits. The kernel masks
  the line when it arrives and the acknowledgement lifts that, so nothing arrives
  twice while the handler runs and nothing raised while it runs is lost. ACPICA's
  handler is the same one a kernel would call from interrupt context; running it
  on a thread is what Linux does and what ACPICA is written to tolerate.
- Two **worker threads** drain `AcpiOsExecute`'s queue.
  `AcpiOsWaitEventsComplete` waits for the queue to be empty and nothing in
  flight; before the workers exist it runs the queue inline, which is the whole
  of the bring-up case.

Everything ACPICA needs to be safe across these is its own, and the locks and
semaphores it asks for are real pthread ones.

General purpose events are enabled with `AcpiUpdateAllGpes` after the walk: a
`_PRW` method says which event belongs to which device, and evaluating one
against a namespace that is still being built is evaluating it against the wrong
thing. The power and sleep buttons are asked for by name when the FADT says they
are fixed events, because a fixed event is not a GPE and ACPICA disables one that
arrives with no handler installed. A button the FADT marks as a control-method
device arrives through the namespace and GPE path instead.

Delivery is exercised by the headless test harness. Its attached `USBTEST`
fixture tells the suite that `tools/run.py` is watching; the suite then parks in
`watch`, logs `ACPI-EVENT power-button`, and has QEMU raise the event through
QMP. What is asserted is the whole path: the line, the interrupt thread, the
interpreter, the handler that counts the press, and the wake back through the
executor's port. It gives up after ten seconds rather than waiting for the
harness to time the boot out, because a failure naming the step it reached beats
one saying the boot stopped. A physical test run skips this case because it has
no external agent that can synthesize the press.

## The interface

[acpi.capnp](acpi.capnp) is what a caller asks. It is reached the way any bound
device is -- the service registers under the class `firmware`, so a caller opens
`firmware/0` through the `DeviceRegistry`. The service's own name,
`firmware.acpi`, is the Device Manager's, and what it answers there is
`DriverProvider`.

`evaluate` answers with what a namespace object produced -- an integer, a string,
a buffer, or a package of those, nested. It is a diagnostic and reads as one: it
hands back what the firmware said in the shape the firmware said it, so a caller
would have to know that the third element of `_BST` is the remaining capacity.
A caller that knows that is one this service should have spared the trouble, so
what a device class is worth asking for belongs in a method of its own, where the
decoding is written once. This is for looking, and for the things nothing has a
method for yet.

The lengths are the firmware's to choose and a message has to fit in a channel,
so buffers, element counts and nesting depth are each bounded; something past a
bound is refused rather than truncated, because half a buffer read as though it
were the whole one is worse than an error. A value that names an object rather
than holding one -- a reference, a processor, a power resource -- comes back as
`other` carrying its type, so one odd element does not cost the package it is in.

`powerOff` and `reset` do not answer, because the caller is gone before a reply
could be written. `watch` answers when there has been an event the caller has not
been told about, and carries a count so that a slow caller learns it missed some.
The service acts on none of them itself: a button press and a battery change are
reported and nothing here decides what they mean.

None of these runs on the executor. Every one is handed to a command thread that
owns the interpreter and resumed on the executor when that thread is finished:
the coroutine handle is the key of a `portSend` back to the executor's own port,
and the `stray` handler turns it back into the handle. A control method may sleep
or wait on an Embedded Controller, and an RPC loop is not somewhere to do either.

`powerOff` and `reset` are the Power service's, which is the only caller either
has and is what decides the order a machine stops in. Both are exercised on this
machine: a headless test run ends by stopping it, and what the harness asserts is
the QMP event QEMU raises when the register write lands. See
[services/power.md](../power.md).

## The Embedded Controller

[ec.cpp](ec.cpp) is the one device ACPICA does not drive itself. An Embedded
Controller is a microcontroller behind two I/O ports, and AML reaches it through
an operation region in the `EmbeddedControl` address space; ACPICA parses such a
region and knows nothing about how to satisfy one. That is why this is inside the
service rather than a driver bound to `acpi:PNP0C09` -- such a driver would be on
the wrong side of the interpreter that needs it.

It is installed between `AcpiEnableSubsystem` and `AcpiInitializeObjects`,
because an `_INI` method may read the controller and one that runs before the
regions work reads nothing. The controller is found by hardware identifier rather
than by the enumeration walk, which happens much later.

One transaction at a time, under a mutex: the handler is reached from whichever
thread is running the interpreter, and two interleaved transactions would each
read the other's byte. A transaction that has not finished in a second gives up,
leaving the method that asked with an error rather than taking the thread that
asked with it. A general purpose event from the controller is queued rather than
served where it arrives, and the query byte is read under the lock while the
`_Qxx` method it names runs after the lock is dropped -- that method will very
likely want a transaction of its own.

**None of this has ever run.** Neither QEMU machine this builds for has an
Embedded Controller, so the search finds nothing and the handler is never
installed. It is the specification's transaction, written from the specification,
and the first laptop it meets is where it will be found out. The ECDT, which
exists so that a controller can be used before the namespace is ready, is not
read either.

## Batteries and the AC adapter

[battery.cpp](battery.cpp) is the one device class this service decodes. The
control-method batteries are found by `PNP0C0A` and the adapter by `ACPI0003`,
by hardware identifier rather than through the enumeration walk, the way the
Embedded Controller is found -- but after `AcpiInitializeObjects` rather than
before it, because `_STA` decides whether a bay holds anything.

`batteries` answers `_BIX` where the firmware has one and `_BIF` where it does
not. They are the same fields in different places: `_BIX` puts a revision in
front and adds six more in the middle, so every index past the low-capacity
warning differs by seven. A package shorter than the revision it claims to be is
refused rather than read as far as it goes, because the fields after the missing
one would be read at the wrong indices.

Three things are reported rather than resolved. `_BST`'s discharging and charging
bits can both be set by a firmware that is wrong, and are carried as they were
read. The capacity unit is the firmware's choice and travels with the figures,
because mWh and mAh are not interchangeable. And a battery whose last full charge
the firmware will not say reports a percentage of 255, which **a caller must draw
as no reading rather than as empty** -- those are different machines and only one
of them is about to stop. The time remaining is left at zero for a rate the
firmware calls unknown, for the same reason: a figure derived from an unknown rate
is a number somebody would believe.

A change arrives as a notification -- `0x80` for the readings and `0x81` for the
description -- and is reported through `watch` as `batteryChanged`, without
saying which device changed, because what a caller does about one is read them
all again. This is the first `AcpiInstallNotifyHandler` in the tree. ACPICA hands
a notification to `AcpiOsExecute` rather than running it where the interrupt
arrived, so the handler runs on a worker thread and not on the one holding the
interpreter.

Neither QEMU machine has a battery or an AC adapter, so there the search finds
nothing and the notify handlers are never installed. The decoding has been
reached on one AMD laptop. The suite's `readAcpiBatteries` accepts either
machine: it checks the rules `Battery` in
[power/power.capnp](../power/power.capnp) sets for a reading -- a percentage no
higher than 100 or exactly 255, no percentage without a last full charge, no
time without a rate, no figures for an empty bay -- and logs each reading. It
cannot check that the figures match the battery; that is read off the log.

## Not implemented

There is no lid and no thermal zone. Both are device classes belonging beside the
battery above, and neither machine this builds for has one.

Sleep states past S5 need a device quiesce and restore protocol that does not
exist.

`_PRT` is not read. PciBus uses message interrupts, and a routed line frequently
could not be represented anyway.

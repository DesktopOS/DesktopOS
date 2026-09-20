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
- The **FADT**, for the interrupt the firmware raises its own events on and the
  register that resets the machine. The reset register is the panic path's;
  poweroff is not the kernel's at all, because S5 needs `\_S5_` out of the DSDT.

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
is programmed. That makes one rule on both machines: a driver that claims a host
bridge maps `registers[0]` and is looking at configuration space.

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
thing. The power and sleep buttons are asked for by name, because a fixed event
is not a GPE and ACPICA disables one that arrives with no handler installed.

Delivery is exercised from the test suite, which logs `ACPI-EVENT power-button`;
`tools/run.py` sees that and has QEMU raise the event. Nothing in the suite can
see what this service logged, so the arrival is not asserted -- look for
`ACPI event:` in the console. A deadlock between the interrupt thread and the
interpreter would hang that boot rather than fail a test, which is the better
failure: it says exactly where it stopped.

## Not implemented

Nothing consumes an event. They are reported and dropped, so there is no
Embedded Controller, battery, lid or thermal support, and no way to ask this
service anything -- it has no interface of its own yet. Sleep states past S5 need
a device quiesce and restore protocol that does not exist.

`_PRT` is not read. PciBus uses message interrupts, and a routed line frequently
could not be represented anyway.

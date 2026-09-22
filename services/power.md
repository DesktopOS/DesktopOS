# Power

The `Power` service stops the machine. It is the one interface anything asks for
a stop through, and the one place the order those steps happen in is written
down.

There is a single reason for it to exist rather than for each caller to assemble
a stop itself. The pieces are in five places -- the compositor knows the windows,
the Loader holds the process handles, the namespace holds the mount table, the
firmware knows `\_S5_`, and the kernel knows PSCI -- and half of them exist on
one architecture only. A caller should ask for a stop, not know that.

## The sequence

[power.cpp](power/power.cpp) holds one of these at a time. Each stage is logged
as it is entered and reported through `watch` as `stageChanged`.

| Stage | What happens |
|---|---|
| `closingWindows` | `Compositor.closeAll` posts the advisory close every window's frame button already sends. A request and not an order. |
| `endingPrograms` | `Loader.endPrograms(apps, grace = 5s)` waits for every app to go, ends what is left, and waits for the memory to come back. |
| `flushing` | `Vfs.flush` puts every mounted volume onto its device and waits for the device. |
| `stopping` | `Acpi.powerOff` or `Acpi.reset` where there is firmware, then `systemPower` where there is not. |

**Only the apps are ended.** What protects a volume is that nothing is still
writing to it when it is flushed, and the things writing to a volume are
programs; the services are what the writing goes through. Ending them would take
the file systems the remaining processes are demand-paged out of, and a process
that is kept then faults on its own code -- which is what happened when an
earlier version of this tried it. They stop when the machine does. A short list
of programs is never ended even as apps: this service, because it is running the
sequence; `Acpi`, because it performs the register write; `Logger`, because the
last step is written to it; and `Compositor`, so there is still a screen.

**`shutdown` and `restart` answer only when they did not work.** A caller that
asked and is still running is one whose machine refused, and the error names the
stage. A caller that never hears back is one whose machine stopped. The sequence
runs as a task of this service's own rather than inside the caller's request,
because the caller is usually one of the apps the sequence ends -- so the channel
a reply would be written on goes while the stop is halfway through it.

**A step that never answers stops the sequence where it is.** The grace period in
`endPrograms` is bounded, and so is the wait for firmware that took a request and
did nothing; nothing else here has a deadline, because there is no way to race an
RPC against a timer in this executor. What that costs is a wedged device leaving
the machine running rather than stopping with one mount unflushed. The bounded
step is the one that matters, because a program refusing to exit is the likely
case and a wedged file system is not.

**The last few log lines can be lost.** The Logger is a process, and a record
written to it just before the register write may not have reached the console.
Keeping the Logger alive makes the common case work and does not make it certain.

## Stopping the machine

Two paths, and the firmware's comes first where there is one.

- **The `Acpi` service**, on x86-64. Turning a PC off is `\_S5_` out of the DSDT,
  which needs the AML interpreter; restarting it is the FADT's reset register.
  Neither call answers, so what follows is a bounded wait for the machine to go.
  See [acpi/acpi.md](acpi/acpi.md).
- **`systemPower`**, everywhere. PSCI `SYSTEM_OFF` and `SYSTEM_RESET` on the virt
  board, which is the only path there -- an aarch64 board here publishes no ACPI
  at all. On a PC it is a reset ladder (0xcf9, the keyboard controller, then a
  triple fault) for a machine whose interpreter is gone, and it cannot turn one
  off.

**The PC ladder has never run.** The `Acpi` service's reset answers first on every
x86-64 machine this boots, so the kernel path is reached only in the case it exists
for, which is the case nothing here can produce. It is written from the registers
and is unexercised, in the same position as the Embedded Controller in
[acpi/acpi.md](acpi/acpi.md). The aarch64 path is exercised by every headless run.

The battery decoding is not exercised under QEMU, for the reason that section
gives: neither machine has a battery. How the suite checks it on a machine that
has one is described there.

## Batteries and the AC adapter

`status` relays what the `Acpi` service decoded, and `watch` relays its
`batteryChanged`. Nothing is decoded twice: the fields and their units are
described once, in [power/power.capnp](power/power.capnp), and
[acpi/battery.cpp](acpi/battery.cpp) fills them in.

An empty battery list is the answer for a machine with none, not a failure --
both machines this builds for are such a machine, so a caller that draws nothing
is the tested path. A percentage of 255 is a battery whose last full charge the
firmware will not say, and **must be drawn as no reading rather than as empty**.

The firmware is watched only while something is parked in `watch`, and the
watching is started by the first such call rather than at start-up. A service
that reaches out before its own first connection has been accepted races the
Loader, which is inside `connect` waiting for this service to answer.

## Authority

Two separate grants, and neither is the message's to claim.

- `systemPower` needs `SystemRights::kPowerOff`, spelled `power` in a manifest.
  [power/power.json](power/power.json) is the only manifest that asks for it.
- `Loader.endPrograms` is refused unless the calling session both provides a
  service and is the program the `power` service's declaration names. The Loader
  minted that session when it created the process, so nothing in the message
  decides it -- and a program somebody launched under the name `Power` provides
  nothing and is refused.

**Any program may still open `power` and stop the machine.** `ServiceRegistry.open`
has no policy: a name goes in and a channel comes back. The session check above
protects the Loader's method, not this service's. Closing that gap means a
`requires` key in a manifest naming the services a program may open, checked in
the Loader's `connectTo` -- separate work, touching every manifest, and not done
here. `shutdown` is the first facility where the absence is a real capability
rather than a theoretical one.

## Asking for a stop

`shutdown [-r|--reboot] [-h|--halt] [reason...]` is the command; the reason is
free text and is logged before anything is ended, so the next boot's log says why
the last one ended. `desktop::power` in [base/power.h](../user-include/base/power.h)
is the synchronous client it and anything else written in straight-line code use.

## Testing

```sh
tools/run.py test aarch64 --headless
tools/run.py test aarch64 --headless --power restart
```

A headless test run stops the machine by default. The suite prints
`POWER-STOP requested` before it prints that the tests passed, which is what
tells `tools/run.py` the run is not over when the suite is; the harness then
waits for QEMU's QMP event and checks its `reason`. With `-no-reboot` a guest
reset arrives as `SHUTDOWN` with `reason: guest-reset` rather than as `RESET`,
which is why the reason and not the event name is what is matched.

**The stop cannot be an ordinary test case.** What it asserts is that the process
asserting it stops existing, so the assertion has to be outside the machine.
`--power none` keeps the old ending, where the suite starts a shell instead;
that is what a person wants when they mean to look at the machine afterwards.

Both architectures and both device sets have to pass, and both `--power` values
are what a change to any of this has to be run under.

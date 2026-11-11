# Idle states

When a processor has nothing to run, its idle thread waits for an interrupt.
Until it is told otherwise, an x86-64 processor halts (`HLT`, ACPI C1) and an
aarch64 processor waits in `WFI`. Halting stops the core's clock but leaves it
powered. The deeper states firmware describes power the core down, but leaving
one takes much longer.

## Who decides what

The firmware describes the states, and only the [Acpi service](../services/acpi/acpi.md#processor-idle-states)
can read that description: it is in each processor's `_CST`, which is AML. The
service decodes it and passes each processor's table to the kernel with
`systemIdleStates`
([common-include/base/system/system.h](../common-include/base/system/system.h)),
which needs the `processor-power` manifest right. The kernel finds the processor
through the MADT entry with that ACPI processor ID or UID.

The kernel decides which state to use for each idle period, since only it knows
when the processor's next timer is due. The loop is in
[arch/x86_64/idle.cpp](arch/x86_64/idle.cpp). Before each wait it expires any
timer whose window has opened, since the processor is awake, and withdraws a
promise to look at the timer queue that nothing queued needs any more
([time.md](time.md#the-timer-queue)).

A table is installed by IPI, which the target handles only with interrupts
enabled. The idle loop chooses and enters a state with interrupts disabled, so
it never sees a table half replaced.

## Entering a state

Each state has an entry method:

- **`kHalt`** is `HLT`, with interrupts enabled.
- **`kMwait`** is `MONITOR` on a line of the idle thread's stack, then `MWAIT`
  with the state's hint and interrupts as break events (ECX bit 0).
- **`kIoRead`** reads a byte from the state's I/O port. The chipset stops the
  core during the read, and a pending interrupt ends the state.

The kernel enters `kMwait` and `kIoRead` states with interrupts disabled. A
pending interrupt still ends the state, and the loop reads the clock before
enabling interrupts, so the period is measured without the handler's time.
`HLT` with interrupts disabled would never end, so a `kHalt` period is not
measured.

The kernel refuses (`kInvalid`) a table it cannot run:

- A `kMwait` state on a processor without `MONITOR`/`MWAIT` and interrupt break
  events (CPUID leaf 5 ECX bits 0 and 1). The Acpi service then retries with
  those states changed to `kHalt`.
- A state past the first on a processor whose local APIC timer can stop in a
  deep state (no ARAT, CPUID leaf 6 EAX bit 2). The timer is the only thing that
  ends an idle period with no device interrupt.
- A first state that is a port read, or exit latencies that decrease.

## Choosing a state

A deeper state is used only when both of these hold:

- The processor's next timer, the one its comparator is armed for, is at least
  twice the state's exit latency away. Twice is Linux's ACPI factor; nothing has
  been measured here to choose another.
- At most four of the last eight measured idle periods were shorter than twice
  the exit latency of the shallowest deep state. Interrupts end idle periods
  that no timer predicts. A processor that keeps being woken early, by a
  touchpad for example, stays in the first state until its periods lengthen
  again. An unmeasured halt counts as not short, so the history recovers even
  where the first state is `HLT`.

The deepest state meeting both is chosen. Otherwise the processor uses the
first state.

When only the history rules out a deep state, and the next timer is far away,
the processor also asks to be woken after twice that state's target residency
(at least 1 ms) and chooses again. A burst of short periods is often followed by
a long quiet stretch. Without this wake, the processor would spend the whole
stretch in the first state, because nothing would make it choose again until the
next burst. On the HP EliteBook 745 G6, kernel-address TLB invalidations arrived
in bursts about every 10 s, and four idle processors spent 98% of a 38-minute
run in C1 that way. Each promotion wake records a long period, so a few of them
clear the history. Linux keeps its scheduler tick running in this situation for
the same reason.

`idledepth=N` on the [boot command line](../library/commandline.md) limits every
processor to the first `N + 1` states, so `idledepth=0` keeps them out of deep
states. It is for asking whether a fault needs deep states.

## Seeing what happened

`systemProcessorInfo` reports, per processor and per state, how many times the
state was entered and the microseconds spent in it. Halts are counted but not
timed. The figures are totals since boot.

It also reports how many calls other processors had each one run by interrupt
(`ipiCall`). Those wake an idle processor whatever the governor predicted, and
in bursts they fill its short-period history. Kernel-address TLB invalidations
still reach every processor; user-address ones reach only the processors running
that address space (see `invalidateUserTlb` in
[include/kernel/memory.h](include/kernel/memory.h)).

## Limitations

- C3 states are not used. ACPI C3 requires bus-master arbitration or a cache
  flush around the state, which the kernel does not do. The Acpi service skips
  them.
- `_CST` is read once, at startup. Firmware that changes the table later (with
  notification `0x81`) is not followed.
- `_PDC` and `_OSC` are not evaluated on processors. Firmware that loads its
  `_CST` only after the OS declares its capabilities, as many Intel machines'
  SSDTs do, gives no states.
- aarch64 has no deeper states. PSCI `CPU_SUSPEND` would need the devicetree's
  `idle-states`, which neither board here provides.
- The governor has not been tuned against measurements. Whether a factor of two
  and four of eight short periods are right for any machine is unknown.

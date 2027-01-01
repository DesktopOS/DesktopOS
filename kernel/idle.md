# Idle states

When a processor has nothing to run, its idle thread waits for an interrupt.
Until it is told otherwise, an x86-64 processor halts (`HLT`, ACPI C1) and an
aarch64 processor waits in `WFI`. Halting stops the core's clock but leaves it
powered. The deeper states firmware describes power the core down, but leaving
one takes much longer. A Mac's processors have [one the kernel knows](#a-macs-processors).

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

A state's target residency is how long an idle period must last for the state to
pay for leaving it: three times its exit latency, as Linux's `intel_idle` takes
for the states it reads from `_CST`. On the Dell XPS 13 that is the 381 and
3144 µs Linux reported for MWAIT 0x21 and 0x60. Linux's `acpi_idle`, which AMD
processors use, takes twice; nothing has been measured here to choose either.

A deeper state is used only when both of these hold:

- The processor's next timer, the one its comparator is armed for, is at least
  the state's target residency away.
- Fewer than half of the last eight measured idle periods (at most three) were
  shorter than the state's target residency. Interrupts end idle periods that no
  timer predicts. A processor that keeps being woken early stays in a state the
  short periods pay for until its periods lengthen again. An unmeasured halt
  counts as long, so the history recovers even where the first state is `HLT`.

The deepest state meeting both is chosen, and otherwise the first state. Each
state is judged by its own residency, so periods that alternate between long and
short keep a processor out of the states only the long ones pay for. On the
XPS 13, a finger resting on the touchpad makes it report about every 7 ms, and
each report starts an I2C read that ends about 1.2 ms later, so the processors
handling those interrupts idle alternately for about 1.2 and 5.3 ms (traced
2026-12-02). Every period is long enough for 0x21 and only half for 0x60, so
they stay in 0x21 while the finger rests there. Entering 0x60 for each long
period, about 140 times a second, made the machine whine, as `idledepth=0` did
not.

When only the history rules out the deepest state the timer leaves time for,
the processor also asks to be woken after twice that state's target residency
(at least 1 ms), and chooses again. A burst of short periods is often followed
by a long quiet stretch. Without this wake, the processor would spend the whole
stretch in a shallow state, because nothing would make it choose again until
the next burst. On the HP EliteBook 745 G6, kernel-address TLB invalidations
arrived in bursts about every 10 s, and four idle processors spent 98% of a
38-minute run in C1 that way. Each promotion wake records a long period, so five
of them clear the history. Linux keeps its scheduler tick running in this
situation for the same reason. On the XPS 13 the wait for 0x60 is about 6.3 ms,
longer than the gaps between the touchpad's reports, so a resting finger causes
no promotion wakes.

The choice is arithmetic in
[include/kernel/idlechoice.h](include/kernel/idlechoice.h), tested on the build
machine against the XPS 13's states and these patterns
([kernel/idlechoice_test.cpp](kernel/idlechoice_test.cpp)). Neither QEMU machine
gives its processors deep states, so a test run does not exercise it.

`idledepth=N` on the [boot command line](../library/commandline.md) limits every
processor to the first `N + 1` states, so `idledepth=0` keeps them out of deep
states. It is for asking whether a fault needs deep states.

## A Mac's processors

On an M1's processors, two bits of a register of their own (`CYC_OVRD`) say what `WFI` does:
stop the clock, or turn the processor's power off. Without power the processor keeps its
stack pointer and system registers and loses its general registers, so the kernel saves the
ones its caller needs on the stack first (`waitWithoutPower` in
[arch/aarch64/kernel.S](arch/aarch64/kernel.S)). What a thread had in them, and in its
floating point registers, is in its trap frame from the switch to the idle thread.

The devicetree says which processors these are, and the kernel gives them two states as they
start ([arch/aarch64/idle.cpp](arch/aarch64/idle.cpp)). The second takes 10 µs to leave, by
OpenBSD's figure, so it pays for itself in 30. The kernel chooses between them
[as above](#choosing-a-state), with interrupts masked from the choice until the period has
been measured. A masked interrupt still ends the wait.

Any other aarch64 processor waits in `WFI` with interrupts enabled, and its waits are counted
but not timed. The suite's `useMacProcessors` looks for time spent without power, and
[the Mac model](../tools/macmodel/README.md) has the processor lose its registers.

A 16-inch MacBook Pro with an M1 Pro drew 10.5 W idle at the desktop, and 13.9 W with
`idledepth=0 pstates=0` (Total System Power in `sysctl sensors`, aarch64 production build on
its charger, the panel lit and Wi-Fi joined, 2027-01-01). With `pstates=0` alone it drew
10.6 W, so nearly all of the difference is the processors' own power.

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

- ACPI C3 states requiring bus-master arbitration or a cache flush around the
  state are not used, since the kernel does neither. The Acpi service skips them,
  keeping only an Intel C3 by `MWAIT` that asks for no bus master avoidance
  ([acpi.md](../services/acpi/acpi.md#processor-idle-states)).
- `_CST` is read once, at startup. Firmware that changes the table later (with
  notification `0x81`) is not followed.
- On aarch64 only an M1's processors have a deeper state. PSCI `CPU_SUSPEND` would need the
  devicetree's `idle-states`, which no board here provides.
- The governor has not been tuned against measurements. Whether a residency of
  three exit latencies and three of eight short periods are right for any machine
  is unknown.

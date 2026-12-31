# Suspending

A machine sleeps one of two ways. Suspending to RAM (ACPI S3) removes power
from everything but memory; this page describes it first. Suspending to idle,
which machines whose firmware sets the FADT's Low Power S0 Idle flag use
instead, keeps everything powered and stops the processors in their deepest
idle states until an interrupt; see [Suspending to idle](#suspending-to-idle).

## Suspending to RAM

Suspending (ACPI S3) stops every processor and removes power from everything
but memory. Waking starts the boot processor at a firmware-chosen address in real
mode, as if from reset, with memory as it was. The kernel's part is to stop every
processor where it is, keep what each needs to carry on, make the register write
that enters the state, and on waking rebuild what power removal took. What comes
before and after (devices, the firmware's `_PTS` and `_WAK`, the order of it all)
is described in [services/power.md](../services/power.md#suspending).

The call is `systemSuspend`
([common-include/base/system/system.h](../common-include/base/system/system.h)),
which needs the `power` right. Only the [Acpi service](../services/acpi/acpi.md#suspending)
calls it, from ACPICA's `AcpiOsEnterSleep`, with the PM1 control values `\_S3_`
gives. It exists on x86-64 only; the virt board's `machineSuspend` answers
`kNoCall`, since it has no sleep registers and QEMU's PSCI has no
`SYSTEM_SUSPEND`.

## Stopping the processors

[arch/x86_64/sleep.cpp](arch/x86_64/sleep.cpp) runs the suspend as a DPC on the
boot processor, whatever processor made the call, since the firmware wakes the
boot processor and that is the context it must return to. The calling thread
waits for the DPC on a semaphore, and does not return before the DPC releases it:
the request and `enter`'s context are on that thread's stack. A caller whose
process is being terminated has its waits refused, so it spins until then
instead.

The DPC sends every other processor the sleep IPI (`kSleepVector`). A processor
taking it counts itself in and spins, still answering ipiCalls by polling: the
vector shares the IPI vector's level, which holds that vector back, and a
processor not yet stopped may be waiting on a TLB shootdown from one that has.
The boot processor waits at dispatch level with interrupts on for the same
reason. A processor that has not stopped within two seconds abandons the
suspend, which returns `kTimedOut`; a suspend asked for while one is under way
returns `kBusy`.

Once every processor has stopped, the boot processor disables interrupts and
moves to the freezing phase, in which nothing can ask anything of anyone. Each
processor then leaves VMX operation if a guest put it there (`suspendGuests`),
records its control registers, descriptor tables, gs and fs bases
and protection level, saves its callee-saved registers and stack with
`saveSleepContext` ([sleep.S](arch/x86_64/sleep.S), a `setjmp`), writes back its
caches, and spins. The boot processor records the I/O APICs' redirection entries,
its memory type ranges, and the clocks, saves its own context, and calls the
machine's `enter`.

[machine/pc/power.cpp](machine/pc/power.cpp)'s `enter` points the FACS's waking
vector at the AP trampoline (`0x8000`, so `0800:0000` in real mode, where a SIPI
with vector 8 enters too), writes back the caches, and writes the PM1 control
registers the FADT names. The machine stops during that write. The registers must
be I/O ports; a FADT naming memory-space registers leaves `machineSuspend`
answering `kNoCall`. If the machine is still running a tenth of a second later,
the write did not take: the other processors are released from their spin with
their state intact, and the call returns `kUnexpected`.

## Waking

The firmware jumps to the trampoline, which takes the boot processor to long mode
in the kernel's address space on the trampoline's stack, with the processor's own
GDT and TSS, as for starting an AP. The TSS descriptor's busy bit is cleared first,
since `ltr` refuses a busy one. `resumeProcessor` then restores the gs and fs bases
first (everything that reads the processor control block, including the debug
output, goes through gs), the IDT, the PAT, the saved memory types if they differ
from what firmware left, the saved `cr4`, `cr3` and `cr0`, the system call
registers, the local APIC (enable, spurious vector, LVT masks, timer mode), the
processor's performance state, and its protection level, and continues from the
saved context with `restoreSleepContext`.

Back in the DPC, the boot processor restores what is shared, then starts each
other processor through INIT-SIPI into the same path, one at a time since they
share the trampoline's stack. When all are back it releases them, each rearms its
local timer, and the DPC wakes the calling thread.

The trampoline's data page at `0x9000` is identity-mapped only in the kernel's own
address space, and the suspend runs in whatever process the boot processor was
interrupted in, so `sleep.cpp` reaches it through the direct map.

What power removal takes, and what puts it back:

| Lost | Restored by |
|---|---|
| Control registers, descriptor tables, gs/fs bases | each processor's saved state |
| PAT, system call MSRs, local APIC setup | the same code as boot (`boot::initializeLocalApic`, `boot::initializeSystemCallRegisters`) |
| Memory types on processors firmware left different | a copy of the boot processor's, written with caches off |
| The IOMMUs' registers | `iommu::resume`, before the I/O APICs, whose entries may name a VT-d unit's ([iommu.md](iommu.md#the-kernels-part)) |
| I/O APIC redirection entries | `restoreIoApics`, from `saveIoApics` |
| The PIT's periodic interrupt, which firmware starts again | `boot::stopLegacyTimer`, as at boot |
| P-states | `resumePerformanceState`, the governor's choice |
| What the machine check banks report | `initializeMachineChecks`, as at boot ([watchdog.md](watchdog.md#machine-checks)) |
| SVM's registers, and translations cached for [guests](guests.md) | `resumeGuests` |
| VMX operation, left before the suspend | the next guest that runs ([guests.md](guests.md#intel)) |
| Energy counter values, which may restart | `resumeEnergyCounters`, which counts on from the next reading ([energy.md](energy.md)) |
| The timestamp counter, which restarts | `resumeMonotonicClock` |

The general-purpose registers and FPU state of whatever each processor was
running are in its trap frame, since every entry to the kernel saves them, so the
saved context only needs what compiled code preserves across a call.

## Suspending to idle

`systemSuspendToIdle` ([system.h](../common-include/base/system/system.h)),
which needs the `power` right, stops the processors without removing power. The
[Acpi service](../services/acpi/acpi.md#suspending) calls it, with the wired
lines that may end the sleep, the firmware's SCI among them. The machine's part
is in [machine/pc/power.cpp](machine/pc/power.cpp), which stops the hardware
watchdog around it since nothing pets it meanwhile, and the processors' in
[arch/x86_64/sleep.cpp](arch/x86_64/sleep.cpp). The virt board answers
`kNoCall`.

The boot processor gathers the others with the sleep interrupt, as for S3. Then
each other processor stops its local timer and waits with interrupts disabled in
the deepest `MWAIT` state it was [given](idle.md), without interrupt break
events, so only the boot processor's store to the line it watches ends the
wait. An interrupt meant for it waits in its request register until then.

Each processor asks for its deepest state once and stays in what it got for the
whole sleep. An Intel core may be set to enter C1 instead when it has been woken
often (C1 auto-demotion, bit 26 of `PKG_CST_CONFIG_CONTROL`), and one core left in C1
keeps the whole package out of its idle states. So every processor, the boot one
included, turns that off before it waits and puts it back afterwards, as Linux does
for s2idle. The XPS 13 DX13260's firmware leaves it on, and locks only the
register's low half.

The boot processor takes any interrupt already raised, stops its own timer,
records the I/O APICs' entries and masks every line but the wake lines. It then
waits in its own deepest `MWAIT` state with interrupt break events, or by polling
where it has none, until a device's vector, a wired line's or a message
interrupt's, is raised. A vector of the kernel's own, such as a timer raised
before it stopped, is taken at `kSync`, above every device's level, and the wait
goes on. The entries are written back, the clocks adjusted, the others released
and every local timer rearmed. `wake` says which vector ended the sleep, its
wired line if it has one (`kNoWakeLine` otherwise), how long the machine slept,
and how deeply, from Intel's residency registers: how long the package spent in each
of its idle states ([package.md](package.md)), and which processor's core was
powered down (core C6 or deeper) for the least time, and for how long. Cores down
throughout and a package that was not point to a device.

Message interrupts cannot be masked centrally, but a suspended device raises
none; one that does ends the sleep. The Acpi service decides after each end
whether to stay awake or suspend again: a firmware event that is only a
battery's report, say, goes back to sleep.

A test build prints `FREEZE entered` as the boot processor starts to wait,
which the headless harness answers with the ACPI power button, since QEMU raises
no event for a guest that only waits. `sleep=idle` on the boot command line has
the Acpi service suspend to idle where it would otherwise use S3, which is how
QEMU tests it; see [services/power.md](../services/power.md#testing).

### Finding what holds the package

A package that stays in C2 with every core down is held there by a device or the
firmware, and the figures after a sleep do not say which. `suspendprobe=5` on the boot
command line ([commandline.md](../library/commandline.md)) has each step of a suspend to
idle followed by a wait, of five seconds here and at most 60, over which the share of the
time the package spent in each idle state is logged
([suspendprobe.h](../user-include/base/suspendprobe.h)). The machine is still awake then,
so the package is held by whatever a running system does as well; the first figure, taken
before any device has suspended, is what the others compare with. The step after which
the package no longer reaches its deep states is the one to look at. If none is, it is
the kernel's own part, above, which the figures after the sleep cover.

The Device Manager measures after each device its driver suspended, xHCI after suspending
its root ports and after arming the empty ones, PciBus after each
function it arms or moves to D3hot, and the Acpi service after arming the firmware's
events, after ignoring the latency limits and after each of the LPS0 device's calls. A
suspend takes as many periods as there are steps, which comes to minutes, and a key
pressed meanwhile may not wake the machine. QEMU has no counters, so there the steps are
logged without figures.

## Time

The monotonic clock carries on from its reading before the suspend: time asleep
is not counted, so no timer fires early for it and every deadline keeps its
distance. That holds for both kinds of sleep. Suspending to idle advances the
realtime clock by the time stamp counter, which keeps running, rather than the
CMOS clock. The realtime clock does count it: it is advanced by what the CMOS clock
measured between the two readings, which keeps any correction made since boot
(an SNTP adjustment, say) where reading the CMOS clock afresh would lose it, at
the CMOS clock's one-second resolution.

## Tested

The headless test suite suspends once on x86-64, with QEMU's q35 and OVMF, and the
harness wakes it over QMP with `system_wakeup`
([services/power.md](../services/power.md#testing)). QEMU resets every device on
waking, so the run exercises every driver's resume as well as this path. On QEMU,
OVMF restores the boot processor's memory types differently from what the kernel
recorded, so every processor has them rewritten; whether real firmware restores
them is not known.

On the HP EliteBook 745 G6, the machine suspends and wakes with the desktop
shown and responsive (2026-10-08). No other physical machine has been tried.

Not exercised: a processor that does not stop (the two-second timeout) and a
write to the PM1 registers that does not take.

Suspending to idle is tested on x86-64 with `sleep=idle`, which the suite's
suspend tests then use; the harness ends each sleep with the ACPI power button.
QEMU's processors have no `MWAIT` states from `_CST`, so there the boot processor
polls and the others spin, and its residency registers read zero, so neither the
package's states nor the cores' are reported.

The Dell XPS 13 DX13260 suspends to idle and wakes by its keyboard or lid, with every core powered
down at least 99% of the time. Its package was in C10 for 99% of six of seven sleeps of 151 s to
11233 s, and in C2 for 99% of the other, for a reason not known (2026-12-07). C10 takes C1 demotion off, devices in D3hot and the USB
controllers halted only once their ports have settled
([drivers/README.md](../drivers/README.md#suspending-to-idle)). It does not reach S0ix; what is
known of that is in
[drivers/xps13-proposal.md](../drivers/xps13-proposal.md#sleep).

# Suspending to RAM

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
processor then records its control registers, descriptor tables, gs and fs bases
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
from what firmware left, the saved `cr3`, `cr4` and `cr0`, the system call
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
| I/O APIC redirection entries | `restoreIoApics`, from `saveIoApics` |
| The PIT's periodic interrupt, which firmware starts again | `boot::stopLegacyTimer`, as at boot |
| P-states | `resumePerformanceState`, the governor's choice |
| Energy counter values, which may restart | `resumeEnergyCounters`, which counts on from the next reading ([energy.md](energy.md)) |
| The timestamp counter, which restarts | `resumeMonotonicClock` |

The general-purpose registers and FPU state of whatever each processor was
running are in its trap frame, since every entry to the kernel saves them, so the
saved context only needs what compiled code preserves across a call.

## Time

The monotonic clock carries on from its reading before the suspend: time asleep
is not counted, so no timer fires early for it and every deadline keeps its
distance. The realtime clock does count it: it is advanced by what the CMOS clock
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

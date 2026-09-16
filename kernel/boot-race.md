# AMD hardware boot investigation

## Evidence from 2026-09-15

The reported test command line is `log=debug heartbeat=2 smp=1 keepconsole=1`.
In the supplied photograph, xHCI thread 20 is ready on run queue 4, CPU 0 is
running its idle thread, and scheduler vector 0x21 is pending. The user reports
that heartbeats continue, scheduler counts increase, and a stalled-period
heartbeat records RIP `0xffffffff801d4872` at IRQL 0.
Extensive QEMU stress testing by the user has not reproduced the hardware stall.

These observations do not establish lost interrupt delivery. The photograph was
taken during a DPC at dispatch level, where a pending scheduler interrupt is
expected. A ready thread in that sample can be a transient wakeup. Sent and taken
counts need not match because IPIs can coalesce. The previous idle diagnostic also
sent its own scheduler IPI, so increasing counts included that probe.

The reported RIP is inside an instruction in the test binary available at the
start of this investigation. Its symbols therefore do not match that hardware
boot. Preserve `kernel/Kernel` and `kernel/Kernel.dbg` from each flashed build;
symbolizing an address against a later build can name unrelated code.

## Wait handoff defect

The wait path assumed a self-IPI would deschedule and resume the current thread
before execution continued after lowering interrupt priority. That assumption can
remove wait registrations before the wait has completed. Separately, a deferred
signal seeing a committed wait could spin while blocking the scheduler needed to
complete that wait.

The explicit handoff and cancellation rules are in
[scheduling.md](scheduling.md). The regression test injects delayed delivery and
a committed signal. This is an independently identified defect, not yet a
confirmed explanation of the photographed hardware stall. Increasing scheduler
counts and IRQL 0 weigh against a persistent DPC spin in that particular run.

## Follow-up hardware report

The user reports that the previous hang no longer occurs and boots usually reach
further after the wait-handoff change. With the kernel console released, the test
application reports two failed checks in `useToybox`. This is progress on the
original symptom, but the individual failed checks have not yet been captured.

The preceding `zsh:15 pipeline stage 1 has a redirection this shell cannot make in
a pipeline` message is expected from `useZsh`'s deliberately rejected pipeline.
`useToybox` failing makes the test application return; later suites do not run.
The reported fan increase after that return is not yet explained.

Without `smp=1`, some boots pause and then show a blue screen without text.
The user subsequently confirmed a roughly ten-second pause on a Ryzen 5 Pro
3500U and captured this production panic:

```text
IPI wait: CPU 2, outstanding 2, queued targets 3, callback 0xffffffff801c0e00
```

The matching production symbols resolve the callback to
`invalidateTlbAddressIpiWorker`, whose body executes `invlpg`. The queued-target
mask names CPUs 0 and 1, which had not consumed CPU 2's request at the sample.
This confirms a TLB shootdown timeout; it does not establish why those CPUs had
not serviced it.

DBG kernels include an IPI watchdog that arms NMI snapshots for the queued target
CPUs after a ten-second wait, once the TSC clock is calibrated. Production kernels
wait without a timeout and do not compile the snapshot storage or reporting. The
panic's stop NMI records the interrupted RIP, RSP, CS, RFLAGS, prior IRQL, volatile
argument registers, process identity, requester mask, outstanding count, and
APIC IRR/ISR words. NMI handlers publish to preallocated per-CPU slots without
logging or taking locks. The panic CPU waits at most 100 ms or a bounded spin
count after sending the NMI, then prints available snapshots. The existing ICR
wait inside `sendNmi` is still unbounded. A missing snapshot is reported.

`FLAGS & 0x200` gives the interrupted IF bit. IRQL 14 or 15 blocks the normal
IPI vector. IRR word 7 bit 0 names pending vector 0xe0; ISR word 7 bit 0 names
that vector in service. The remaining ISR words can identify another active
interrupt class. Resolve captured RIPs against this new build's saved symbols.
The snapshots occur after timeout reporting, so they describe the stopped state,
not every instruction executed during the ten-second wait. The panic path clears
the first two console rows before printing and allows other CPUs to continue until
the reason is printed; these are limitations of the reporting path, not established
causes of the panic.

Panic display initialization clears only the first two rows and prints
the reason first, so it does not need a full-screen repaint to expose the reason.
This does not address concurrent framebuffer writers or recursive panic faults.

For the next IPI-timeout hardware capture, keep the command line that reproduces
the panic and photograph the first `KERNEL PANIC:` line, the `CPU` snapshots with their
`IRR`/`ISR` rows, and any subsequent trace. Keep the
matching kernel and debug symbols with that USB image. If the screen is still
blank, record whether the blue region occupies only the first two console rows
or more of the display.

## Reading the next capture

Keep the command line unchanged for the first comparison. Capture two consecutive
heartbeat groups during a stall, including:

- `Heartbeat`: interrupted RIP and IRQL, process/idle accounting and console state.
- `Progress`: current thread's raw state, CPU 0 scheduler and completed-DPC deltas,
  and active DPC callback address. An unchanged callback and no completed-DPC
  progress point to a callback that has not returned.
- `APIC`: eight request words followed by eight in-service words, in ascending
  vector order. Word 1 contains DPC bit 0 (0x20) and scheduler bit 1 (0x21).
  Word 6 includes the sampling timer's own bit 16 (0xd0); that bit is expected.
- `Clock`: scheduler/timer deadline state and the earliest queued timer. Repeated
  overdue timers with completed-DPC progress need a different investigation from
  a DPC callback that never returns. The deadline is sampled after consuming the
  current expiry; `18446744073709551615` means no next request at that instant,
  and a zero APIC count is normal for a one-shot timer that has just fired.
- `Idle`: ready threads are repeated with cumulative CPU time. Increasing xHCI
  CPU time means it is running between samples. Wait-handoff counters report
  observed delayed delivery and signals aborting committed waits; the boot
  regression tests can contribute to those totals.

These are passive observations: the idle dump no longer sends a diagnostic IPI.
Console writes still change timing. Timer samples cannot diagnose a CPU stuck
with interrupts disabled or masked above timer priority.

Resolve RIP and active callback addresses against the matching symbols:

```sh
llvm-symbolizer --obj=build-x86_64/kernel/Kernel.dbg --inlines 0xffffffff...
```

## Validation

On 2026-09-16, the panic display fix was restored: initialization clears two rows
and the reason is printed first with `KERNEL PANIC:`. A temporary x86_64 panic
after `consoleRelease()` produced readable text in a 3840x2160 QEMU framebuffer
capture with `--hardware`. The trigger was removed and the normal image rebuilt.
This checks the display path, not reproduction of the hardware IPI timeout.

The full system suites passed with `python3 tools/run.py test x86_64 --headless`,
`python3 tools/run.py test aarch64 --headless`, and the aarch64 `--hardware`
variant. The x86_64 `--hardware` run reported one failed `usePosixFiles` check;
the captured log did not identify the individual assertion. The runner now
recognizes the new panic prefix as a failed boot.

After guarding the watchdog and snapshots with `DBG`, the x86_64 production
build passed. Inspection of the processor objects and kernel images confirmed
that snapshot symbols and the watchdog message are present in DBG and absent
from production. The x86_64 headless test run reached memory-pressure testing
but timed out after 300 seconds, with no IPI panic in the captured log.
The x86_64 `--hardware` run also timed out after 300 seconds; its last output was
PS/2 mouse initialization, with no panic reported.

On 2026-09-15, the wait-handoff checks and full system suite passed with:

```sh
tools/run.py test aarch64 --headless
tools/run.py test aarch64 --headless --hardware
tools/run.py test x86_64 --headless --command-line 'heartbeat=2 smp=1 keepconsole=1'
tools/run.py test x86_64 --headless --hardware --command-line 'heartbeat=2 smp=1 keepconsole=1'
```

As a negative control, temporarily removing the handoff wait while retaining the
test's delayed scheduler request produced `A committed wait returned before its
timeout` on aarch64. The fixed handoff was restored before the final suite runs.
This validates detection of the code defect, not reproduction of the AMD stall.

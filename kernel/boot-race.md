# AMD hardware boot investigation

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

Resolve RIP and active callback addresses against the matching symbols:

```sh
llvm-symbolizer --obj=build-x86_64/kernel/Kernel.dbg --inlines 0xffffffff...
```

On the AMD laptop, two or more CPUs intermittently hang during boot with debug
logging to the framebuffer. Some runs end in an IPI wait panic for a TLB
invalidation callback; others stop with no readable panic. Lower log volume or
user log output to just the debug port (without drawing on console) yielded
successful boots in the reported
runs. Removing the debug output lock did NOT prevent a hang. Tests of other IPI
traffic and a 5 ms high-IRQL hold did not reproduce it in the reported runs.
These observations keep framebuffer output and its interaction with concurrent
CPU activity in scope; they do not establish that an IPI was lost.

The firmware framebuffer uses PAT entry 4 for its write-combining kernel
mapping. The boot CPU now programs that entry before creating the mapping; APs
program their own PAT during startup. A hardware boot with this ordering still
reached an IPI wait panic, so the ordering fix does not resolve the hang.

Panic output now starts drawing the reason without clearing framebuffer rows
first. Ordinary debug writers stop when a panic begins, while trap-frame and
stack output use the lock-free panic writer. Hardware validation of this panic
path and root-cause investigation of the boot hang remain open. Panic output has
been unreliable and may be related to the other console drawing/hang issues.
